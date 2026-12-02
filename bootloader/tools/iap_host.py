#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""STM32F103 Bootloader 上位机：UART / CAN 共用一套升级流程。

依赖：
    UART: pip install pyserial
    CAN : pip install python-can

用法：
    python iap_host.py uart --port COM5 --baud 115200 app.bin
    python iap_host.py can  --interface slcan --channel COM6 --bitrate 500000 app.bin

协议（与 bootloader/Inc/boot.h 一致）：
    UART 帧: AA 55 | CMD | LEN_L LEN_H | PAYLOAD | CRC16_L CRC16_H
    CAN 帧 : byte0=CMD, DATA 的 byte1..2=seq(LE), byte3..7=5 字节数据
    START  : payload = app_len(4, LE)
    END    : payload = app_crc32(4, LE)
    ACK    : payload = status(1) + next_seq(2, LE)
"""

import argparse
import struct
import sys
import time
import zlib

# ============================================================================
# 协议常量：必须和 bootloader/Inc/boot.h 完全一致
#
# UART 帧：
#   AA 55 | CMD | LEN_L LEN_H | PAYLOAD | CRC16_L CRC16_H
#   CRC16 覆盖 CMD+LEN+PAYLOAD，不覆盖 AA55
#
# CAN 帧（经典 CAN，8 字节）：
#   START: [0x01, 0, len0..len3, 0, 0]
#   DATA : [0x02, seq_L, seq_H, data0..data4]  -> 每帧 5 字节数据
#   END  : [0x03, 0, crc0..crc3, 0, 0]
#   ACK  : [0x81, status, next_seq_L, next_seq_H]
# ============================================================================

SOF = b"\xAA\x55"

CMD_START = 0x01
CMD_DATA = 0x02
CMD_END = 0x03
CMD_ABORT = 0x04
CMD_PING = 0x05
CMD_ACK = 0x81

STATUS_OK = 0
STATUS_CRC = 1
STATUS_SEQ = 2
STATUS_FLASH = 3
STATUS_LEN = 4
STATUS_STATE = 5
STATUS_VERIFY = 6

ACK_EVERY = 8
UART_CHUNK = 256
CAN_CHUNK = 5
APP_MAX_SIZE = 238 * 1024

STATUS_TEXT = {
    STATUS_OK: "OK",
    STATUS_CRC: "CRC",
    STATUS_SEQ: "SEQ",
    STATUS_FLASH: "FLASH",
    STATUS_LEN: "LEN",
    STATUS_STATE: "STATE",
    STATUS_VERIFY: "VERIFY",
}


def crc16(data: bytes) -> int:
    """CRC16-CCITT-FALSE: poly=0x1021, init=0xFFFF."""
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def make_uart_frame(cmd: int, payload: bytes = b"") -> bytes:
    """把一个命令编码成 UART 帧：AA55 + CMD + LEN + PAYLOAD + CRC16。"""
    body = bytes([cmd]) + struct.pack("<H", len(payload)) + payload
    return SOF + body + struct.pack("<H", crc16(body))


def parse_ack_payload(payload: bytes):
    """ACK payload 固定 3 字节：status + next_seq(LE)。"""
    if len(payload) < 3:
        return None
    status = payload[0]
    next_seq = struct.unpack("<H", payload[1:3])[0]
    return status, next_seq


class UartLink:
    def __init__(self, port: str, baud: int):
        try:
            import serial
        except ImportError:
            raise SystemExit("缺少 pyserial：pip install pyserial")
        self.ser = serial.Serial(port, baud, timeout=0.02, write_timeout=2.0)
        self.buf = bytearray()
        time.sleep(0.1)
        self.ser.reset_input_buffer()

    def close(self):
        self.ser.close()

    def drain(self):
        """丢掉延迟到达的旧 ACK，避免下一窗口把它当成本窗口的确认。"""
        self.buf.clear()
        self.ser.reset_input_buffer()

    def send_frame(self, cmd: int, payload: bytes = b""):
        self.ser.write(make_uart_frame(cmd, payload))
        self.ser.flush()

    def send_start(self, length: int):
        self.send_frame(CMD_START, struct.pack("<I", length))

    def send_data(self, seq: int, data: bytes):
        self.send_frame(CMD_DATA, struct.pack("<H", seq) + data)

    def send_end(self, crc: int):
        self.send_frame(CMD_END, struct.pack("<I", crc))

    def send_ping(self):
        self.send_frame(CMD_PING)

    def _parse_one(self):
        """从缓冲区里尝试解析一帧；没有完整帧就返回 None。

        这里不假设一次 read 正好读到一帧：
        USB 串口可能把一帧拆成多次、也可能多帧粘在一起。
        """
        while len(self.buf) >= 7:
            start = self.buf.find(SOF)
            if start < 0:
                # 只收到帧头的前半截 0xAA 时不能整段清掉，否则下一段 0x55 会被漏掉
                if self.buf and self.buf[-1] == SOF[0]:
                    del self.buf[:-1]
                else:
                    self.buf.clear()
                return None
            if start > 0:
                del self.buf[:start]
            if len(self.buf) < 7:
                return None

            cmd = self.buf[2]
            plen = struct.unpack("<H", bytes(self.buf[3:5]))[0]
            if plen > 260:
                del self.buf[0]
                continue
            total = plen + 7
            if len(self.buf) < total:
                return None

            body = bytes(self.buf[2:5 + plen])
            crc_rx = struct.unpack("<H", bytes(self.buf[5 + plen:total]))[0]
            if crc16(body) != crc_rx:
                del self.buf[0]
                continue

            payload = bytes(self.buf[5:5 + plen])
            del self.buf[:total]
            return cmd, payload
        return None

    def wait_ack(self, timeout: float):
        """在 timeout 内等待一条 ACK；返回 (status, next_seq) 或 None。"""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            item = self._parse_one()
            if item is not None:
                cmd, payload = item
                if cmd == CMD_ACK:
                    return parse_ack_payload(payload)
                continue
            chunk = self.ser.read(max(1, self.ser.in_waiting))
            if chunk:
                self.buf.extend(chunk)
        return None


class CanLink:
    def __init__(self, interface: str, channel: str, bitrate: int):
        try:
            import can
        except ImportError:
            raise SystemExit("缺少 python-can：pip install python-can")
        self.can = can
        self.bus = can.Bus(interface=interface, channel=channel, bitrate=bitrate)

    def close(self):
        self.bus.shutdown()

    def drain(self):
        while self.bus.recv(timeout=0.0) is not None:
            pass

    def _send(self, data: bytes):
        """发送一条标准帧到 0x7E0；DLC 按实际长度填。"""
        msg = self.can.Message(
            arbitration_id=0x7E0,
            is_extended_id=False,
            data=data,
            dlc=len(data),
        )
        self.bus.send(msg)

    def send_start(self, length: int):
        data = bytearray(8)
        data[0] = CMD_START
        data[2:6] = struct.pack("<I", length)
        self._send(bytes(data))

    def send_data(self, seq: int, data: bytes):
        """DATA 帧：CMD + 16 位 seq + 最多 5 字节数据，正好 8 字节。"""
        if len(data) > CAN_CHUNK:
            raise ValueError("CAN data chunk too large")
        frame = bytearray(3 + len(data))
        frame[0] = CMD_DATA
        frame[1:3] = struct.pack("<H", seq)
        frame[3:] = data
        self._send(bytes(frame))

    def send_end(self, crc: int):
        data = bytearray(8)
        data[0] = CMD_END
        data[2:6] = struct.pack("<I", crc)
        self._send(bytes(data))

    def send_ping(self):
        self._send(bytes([CMD_PING]))

    def wait_ack(self, timeout: float):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            remain = max(0.0, deadline - time.monotonic())
            msg = self.bus.recv(timeout=remain)
            if msg is None:
                return None
            if msg.arbitration_id != 0x7E1 or msg.is_extended_id:
                continue
            if len(msg.data) >= 4 and msg.data[0] == CMD_ACK:
                status = msg.data[1]
                next_seq = struct.unpack("<H", bytes(msg.data[2:4]))[0]
                return status, next_seq
        return None


def transfer(link, image: bytes, chunk: int, label: str):
    """一次完整升级：START -> 多个 DATA 窗口 -> END。

    窗口/重传规则：
      - 每 ACK_EVERY(8) 帧发一个窗口，然后等 ACK；
      - ACK 里的 next_seq 小于本地 seq，说明中间丢了帧/ACK，
        从 next_seq 对应的 offset 回退重发；
      - 超时先发 PING，让 Boot 报当前 next_seq，再回退。
    """
    if len(image) == 0:
        raise SystemExit("固件为空")
    if len(image) > APP_MAX_SIZE:
        raise SystemExit(f"固件 {len(image)} B 超过 App 区上限 {APP_MAX_SIZE} B")

    image_crc = zlib.crc32(image) & 0xFFFFFFFF
    print(f"[{label}] image={len(image)} B crc32=0x{image_crc:08X}")

    # 上电后 Bootloader 只等 3 秒。这里重试几次，方便“先运行脚本，再复位板子”。
    ack = None
    for attempt in range(5):
        link.drain()
        link.send_start(len(image))
        ack = link.wait_ack(1.2)
        if ack is not None:
            break
        print(f"[!] START 无响应，重试 {attempt + 1}/5（可以现在复位板子）")

    if ack is None:
        raise SystemExit("START 没有 ACK：检查接线/波特率，或让 App 先调用 BootApp_RequestUpgrade()")
    if ack[0] != STATUS_OK:
        raise SystemExit(f"START 被拒绝: {STATUS_TEXT.get(ack[0], ack[0])}")
    print("[*] START OK")

    frames = []          # [(seq, data)]
    seq = 0
    offset = 0
    last_report = -1

    while offset < len(image):
        link.drain()
        block = []
        for _ in range(ACK_EVERY):
            if offset >= len(image):
                break
            data = image[offset:offset + chunk]
            offset += len(data)
            block.append((seq, data))
            frames.append((seq, data))
            seq += 1

        for frame_seq, frame_data in block:
            link.send_data(frame_seq, frame_data)

        ack = link.wait_ack(2.0)
        if ack is None:
            link.send_ping()
            ack = link.wait_ack(2.0)
        if ack is None:
            raise SystemExit("DATA 等待 ACK 超时：检查线缆/终端电阻/波特率")

        status, ack_seq = ack
        if status == STATUS_SEQ:
            pass  # 按 ack_seq 回退重传
        elif status != STATUS_OK:
            raise SystemExit(f"目标拒绝数据: {STATUS_TEXT.get(status, status)}")

        if ack_seq > seq:
            raise SystemExit(f"ACK 序号异常: ack={ack_seq} local={seq}")

        if ack_seq < seq:
            # 目标只确认到 ack_seq，回退到它期望的第一帧
            new_offset = sum(len(d) for s, d in frames if s < ack_seq)
            frames = frames[:ack_seq]
            seq = ack_seq
            offset = new_offset
            print(f"[!] 重传: next_seq={seq} offset={offset}")
            continue

        percent = int(offset * 100 / len(image))
        if percent >= last_report + 5 or offset == len(image):
            last_report = percent
            print(f"[*] {percent:3d}%  {offset}/{len(image)}")

    link.drain()
    link.send_end(image_crc)
    ack = link.wait_ack(6.0)
    if ack is None:
        raise SystemExit("END 没有 ACK：CRC 校验或写 Meta 失败")
    if ack[0] != STATUS_OK:
        raise SystemExit(f"升级失败: {STATUS_TEXT.get(ack[0], ack[0])}")

    print("[+] 升级成功，目标将跳转到 App")


def main():
    parser = argparse.ArgumentParser(description="STM32F103 UART/CAN Bootloader 上位机")
    parser.add_argument("--selftest", action="store_true", help="只跑 CRC 自检")
    sub = parser.add_subparsers(dest="transport")

    p_uart = sub.add_parser("uart", help="通过 USART1 升级")
    p_uart.add_argument("firmware", help="app.bin")
    p_uart.add_argument("--port", required=True, help="COM5 / /dev/ttyUSB0")
    p_uart.add_argument("--baud", type=int, default=115200)

    p_can = sub.add_parser("can", help="通过 CAN1 升级")
    p_can.add_argument("firmware", help="app.bin")
    p_can.add_argument("--interface", default="slcan", help="slcan/pcan/vector/socketcan")
    p_can.add_argument("--channel", required=True, help="COM6 / can0 / PCAN_USBBUS1")
    p_can.add_argument("--bitrate", type=int, default=500000)

    args = parser.parse_args()

    if args.selftest:
        assert crc16(b"123456789") == 0x29B1
        assert (zlib.crc32(b"123456789") & 0xFFFFFFFF) == 0xCBF43926
        print("CRC selftest OK")
        return

    if args.transport is None:
        parser.print_help()
        return

    with open(args.firmware, "rb") as fp:
        image = fp.read()

    if args.transport == "uart":
        link = UartLink(args.port, args.baud)
        try:
            transfer(link, image, UART_CHUNK, "UART")
        finally:
            link.close()
    else:
        link = CanLink(args.interface, args.channel, args.bitrate)
        try:
            transfer(link, image, CAN_CHUNK, "CAN")
        finally:
            link.close()


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\n已取消")
        sys.exit(1)
