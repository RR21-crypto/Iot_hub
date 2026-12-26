"""Sign an ESP-IDF firmware .bin into a verified Anna Hub .aota package.

Format (156-byte little-endian header followed by raw .bin payload):
  magic[8]        "ANNAOTA1"
  header_ver      uint16 = 1
  flags           uint16 = 0
  payload_size    uint32
  board_id[32]    NUL-padded ASCII board identifier
  sha256[32]      SHA-256 of raw payload
  sig_len         uint16 (DER ECDSA P-256 signature length, <= 72)
  reserved        uint16 = 0
  sig[72]         DER ECDSA signature over (header_ver(le16) || flags(le16) || payload_size(le32) || board_id[32] || sha256[32])

Usage:
  python tools/sign_ota.py C:/esp/build_hub/anna_display.bin out.aota --key C:/esp/keys/anna_ota_priv.pem
"""
import argparse
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile

MAGIC = b"ANNAOTA1"
HEADER_VER = 1
BOARD_ID = b"waveshare-s3-touch-lcd-4-v3"
HEADER_FMT = "<8sHHI32s32sHH72s"
HEADER_SIZE = struct.calcsize(HEADER_FMT)
assert HEADER_SIZE == 156


def find_openssl():
    for cand in (shutil.which("openssl"), r"C:\Program Files\Git\usr\bin\openssl.exe"):
        if cand and os.path.exists(cand):
            return cand
    raise RuntimeError("openssl executable not found")


def sign_file(bin_path, out_path, key_path, board_id=BOARD_ID):
    if len(board_id) >= 32:
        raise ValueError("board_id must be < 32 bytes")
    with open(bin_path, "rb") as f:
        payload = f.read()
    if not payload:
        raise ValueError("empty input firmware")

    sha = hashlib.sha256(payload).digest()
    board_padded = board_id.ljust(32, b"\x00")
    sign_msg = struct.pack("<HHI", HEADER_VER, 0, len(payload)) + board_padded + sha

    ossl = find_openssl()
    with tempfile.NamedTemporaryFile(delete=False) as tf_in, tempfile.NamedTemporaryFile(delete=False) as tf_sig:
        in_name, sig_name = tf_in.name, tf_sig.name
        tf_in.write(sign_msg)
    try:
        subprocess.run(
            [ossl, "dgst", "-sha256", "-sign", key_path, "-out", sig_name, in_name],
            check=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        with open(sig_name, "rb") as f:
            sig = f.read()
    finally:
        for p in (in_name, sig_name):
            if os.path.exists(p):
                os.remove(p)

    if len(sig) == 0 or len(sig) > 72:
        raise RuntimeError(f"unexpected DER ECDSA signature length: {len(sig)}")

    hdr = struct.pack(
        HEADER_FMT,
        MAGIC,
        HEADER_VER,
        0,
        len(payload),
        board_padded,
        sha,
        len(sig),
        0,
        sig.ljust(72, b"\x00"),
    )
    with open(out_path, "wb") as f:
        f.write(hdr)
        f.write(payload)

    print(f"Signed {out_path} ({len(payload)} bytes payload, sha256={sha.hex()[:16]}..., sig={len(sig)} B)")


def main():
    ap = argparse.ArgumentParser(description="Sign Anna Hub firmware .bin to .aota")
    ap.add_argument("input_bin", help="Path to ESP-IDF firmware .bin")
    ap.add_argument("output_aota", help="Path to output signed .aota file")
    ap.add_argument("--key", default=r"C:\esp\keys\anna_ota_priv.pem", help="ECDSA P-256 private key PEM")
    ap.add_argument("--board", default=BOARD_ID.decode(), help="Target board ID")
    args = ap.parse_args()
    sign_file(args.input_bin, args.output_aota, args.key, args.board.encode("ascii"))


if __name__ == "__main__":
    try:
        main()
    except Exception as e:
        print(f"error: {e}", file=sys.stderr)
        sys.exit(1)
