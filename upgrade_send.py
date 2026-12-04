# -*- coding: utf-8 -*-
"""
串口升级发送端
把 app.bin 按自定义协议发给 STM32 bootloader，实现 OTA 升级。

协议（PC -> boot，一帧）:
    [0xAA][0x55][CMD][LEN_L][LEN_H][DATA*LEN][CHK]
    CMD : 0x01=START(总长+版本)  0x02=DATA(数据块)  0x03=END(结束)
    LEN : 2字节小端，DATA 长度
    CHK : CMD 到最后一个 DATA 字节的逐字节异或

boot -> PC: 0x06=ACK；DATA/END 使用 0x15=NACK；START NACK 后跟当前版本 uint32
"""
import argparse
import serial
import sys
import time
import binascii
from pathlib import Path

from tools.package_stm32_firmware import (
    ImageFormatError,
    build_package,
    parse_and_validate_package,
)

# 下面是直接双击/不带参数运行时使用的默认值。
# 更推荐在命令行传 --port 和 --bin，这样换串口、换固件时不需要改源代码。
PORT     = "COM4"                                   # 串口号，设备管理器看 CH340
BAUD     = 115200
BIN_PATH = r"D:\jieli_project\bootloader_ac6_test\Objects\app_payload.bin"
VERSION  = 19                                        # 每次发布前由用户手动加 1
CHUNK    = 256                                      # 块大小，和 boot 端一致
# ================================================

MAGIC1, MAGIC2 = 0xAA, 0x55
CMD_START      = 0x01
CMD_DATA       = 0x02
CMD_END        = 0x03
ACK, NACK      = 0x06, 0x15
VERSION_UNAVAILABLE = 0xFFFFFFFF
START_OK, START_VERSION_TOO_LOW, START_FAILED = range(3)
MAX_RETRY      = 3        # 每帧最多重试次数（不含首次发送）
APP_MAX        = 0xC000   # 48KB，和 boot 端 APP_ADDR_END-APP_ADDR 一致


def load_firmware_image(path, version=VERSION):
    """读取 App payload，在内存中添加包头并验证，串口打开前拒绝错误镜像。"""
    payload = Path(path).read_bytes()
    fw = build_package(payload, version)
    info = parse_and_validate_package(fw)
    if len(fw) > APP_MAX:
        raise ImageFormatError(f"固件包超过 STM32 App 区上限 {APP_MAX} 字节")
    return fw, info


def parse_args():
    parser = argparse.ArgumentParser(description="读取 App payload、现场打包并通过串口发送 STM32 固件")
    parser.add_argument("--port", default=PORT, help="升级串口，例如 COM4")
    parser.add_argument("--baud", default=BAUD, type=int, help="串口波特率")
    parser.add_argument("--bin", dest="bin_path", default=BIN_PATH, help="App payload bin 路径")
    return parser.parse_args()


def checksum(cmd, data):
    """CHK = cmd ^ len_low ^ len_high ^ 所有 data 字节"""
    chk = cmd
    chk ^= len(data) & 0xFF
    chk ^= (len(data) >> 8) & 0xFF
    for b in data:
        chk ^= b
    return chk & 0xFF


def send_frame(ser, cmd, data):
    """按照 Boot 约定，把命令、长度、数据和异或校验拼成一帧后发送。"""
    frame = bytearray([MAGIC1, MAGIC2, cmd,
                       len(data) & 0xFF, (len(data) >> 8) & 0xFF])
    frame += bytearray(data)
    frame.append(checksum(cmd, data))
    ser.write(frame)


def wait_ack(ser):
    """等待 Boot 的单字节应答；None 表示在串口超时时间内没有收到数据。"""
    r = ser.read(1)
    if not r:
        return None      # 超时
    return r[0]


def send_with_retry(ser, cmd, data, desc):
    """发一帧等 ACK；超时或 NACK 就重发同一帧，最多 MAX_RETRY 次。返回是否收到 ACK。"""
    for attempt in range(MAX_RETRY + 1):
        ser.reset_input_buffer()          # 清掉可能残留的旧 ACK，避免串扰
        send_frame(ser, cmd, data)
        a = wait_ack(ser)
        if a == ACK:
            return True
        reason = "NACK" if a == NACK else "超时"
        print(f"  {desc} {reason}，重试 {attempt + 1}/{MAX_RETRY} ...")
    return False


def send_start_with_retry(ser, data, download_version):
    """发送 START；收到 NACK 后读取 Boot 附带的当前 App 版本。"""
    for attempt in range(MAX_RETRY + 1):
        ser.reset_input_buffer()
        send_frame(ser, CMD_START, data)
        response = wait_ack(ser)
        if response == ACK:
            return START_OK
        if response == NACK:
            raw_version = ser.read(4)
            if len(raw_version) == 4:
                current_version = int.from_bytes(raw_version, "little")
                if current_version == VERSION_UNAVAILABLE:
                    print("  当前 App 固件版本：不可用")
                else:
                    print(f"  当前 App 固件版本：{current_version}")
                print(f"  本次下发固件版本：{download_version}")
                if current_version != VERSION_UNAVAILABLE and download_version <= current_version:
                    print(f"  版本过低，无法升级，下发版本 {download_version}")
                    return START_VERSION_TOO_LOW
                reason = "NACK（非版本门槛错误）"
            else:
                reason = "NACK 后版本信息不完整"
        else:
            reason = "超时"
        if attempt < MAX_RETRY:
            print(f"  START {reason}，重试 {attempt + 1}/{MAX_RETRY} ...")
    return START_FAILED


def main():
    args = parse_args()

    # 1) 读取 Keil 导出的 App payload，并使用脚本顶部 VERSION 现场生成完整 OTA 包。
    try:
        fw, info = load_firmware_image(args.bin_path, VERSION)
    except FileNotFoundError:
        print(f"找不到 App payload: {args.bin_path}")
        print("请先在 Keil 中完整构建 Target_AC6")
        sys.exit(1)
    except ImageFormatError as e:
        print(f"固件包无效: {e}")
        sys.exit(1)

    version = info["version"]
    total = info["total_size"]
    print(f"App payload: {args.bin_path}")
    print(f"目标ID: 0x{info['target_id']:08X}  version={version}")
    print(f"本次下发固件版本：{version}")
    print(f"大小: {total} 字节 (payload {info['payload_size']} 字节)")
    print(f"payload CRC32: 0x{info['payload_crc32']:08X}")

    # 现有 PC 推送协议的 END 仍校验传输整包；它与头中的 payload CRC 各司其职。
    crc = binascii.crc32(fw) & 0xFFFFFFFF
    print(f"传输整包 CRC32: 0x{crc:08X}")

    if total == 0 or total > APP_MAX:
        print("固件大小非法(0 或 >48KB)")
        sys.exit(1)

    # 2) 打开串口。只有固件包完成本地校验后才碰硬件，减少刷入错误文件的机会。
    try:
        ser = serial.Serial(args.port, args.baud, timeout=2)
    except Exception as e:
        print(f"打开串口失败: {e}")
        sys.exit(1)
    ser.reset_input_buffer()
    time.sleep(0.05)
    print(f"串口 {args.port} @ {args.baud} 已打开\n")

    # 3) START 帧：总长(4字节小端) + 版本号(4字节小端)，boot 据此比较版本
    print("① 发送 START ...")
    start_data = total.to_bytes(4, "little") + version.to_bytes(4, "little")
    start_result = send_start_with_retry(ser, start_data, version)
    if start_result != START_OK:
        if start_result == START_VERSION_TOO_LOW:
            ser.close()
            sys.exit(1)
        print("  START 失败，升级中止")
        ser.close()
        sys.exit(1)
    print("  START OK\n")

    # 4) 分块发送 DATA。
    # 每帧 DATA 的第一个字节不是固件内容，而是块序号 seq；其后才是最多 256 字节固件数据。
    sent, n = 0, 0
    while sent < total:
        chunk = fw[sent:sent+CHUNK]
        data = bytes([n]) + chunk           # [seq][固件数据...]，seq 从 0 递增（和 boot expected_seq 对齐）
        if not send_with_retry(ser, CMD_DATA, data, f"第{n+1}块"):
            print(f"  第{n+1}块失败，升级中止")
            sys.exit(1)
        sent += len(chunk)
        n += 1
        print(f"  第{n}块: {len(chunk)} 字节 -> ACK  ({sent}/{total})")

    print("")

    # 5) END 帧（携带整包 CRC32，4 字节小端）
    print("② 发送 END (CRC32) ...")
    for attempt in range(MAX_RETRY + 1):
        ser.reset_input_buffer()
        send_frame(ser, CMD_END, crc.to_bytes(4, "little"))
        a = wait_ack(ser)
        if a == ACK:
            print("  END OK，boot 已跳到 app")
            break
        if a == NACK:
            print("  END 失败 (CRC 校验不过，固件损坏)，请重新升级")
            break
        if attempt < MAX_RETRY:
            print(f"  END 超时，重试 {attempt + 1}/{MAX_RETRY} ...")
        else:
            print("  END 后未收到 ACK（可能 boot 已跳到 app）")

    ser.close()
    print("\n升级流程结束")


if __name__ == "__main__":
    main()
