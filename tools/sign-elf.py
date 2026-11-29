#!/usr/bin/env python3
"""Sign the Store UI for the CDN self-update that Store-Loader verifies (RSA PRX, rsa_check.c).

Writes next to the elf:
  homebrew.elf.sig  SHA-256 PKCS#1 v1.5 signature as hex bytes (mbedtls rsa_sign format)
  remote.md5        changes with every release, so consoles fetch the new elf

Upload homebrew.elf, homebrew.elf.sig and remote.md5 together to <CDN>/update/.
Sign the exact file you upload: any rebuild changes the elf and invalidates the signature.

usage: python tools/sign-elf.py [path/to/homebrew.elf] [--key keys/rsa_priv.txt]
The key is the mbedtls text key (N, E, D, ... lines) kept in keys/, which git ignores.
"""
import argparse
import hashlib
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SHIPPED_PUB = os.path.join(ROOT, "App Media-Assets", "Media", "rsa.pub")
SHA256_DIGEST_INFO = bytes.fromhex("3031300d060960864801650304020105000420")


def read_mbedtls_key(path):
    fields = {}
    with open(path) as f:
        for line in f:
            m = re.match(r"\s*(\w+)\s*=\s*([0-9A-Fa-f]+)\s*$", line)
            if m:
                fields[m.group(1)] = int(m.group(2), 16)
    return fields


def pkcs1_v15_sha256(data, k):
    t = SHA256_DIGEST_INFO + hashlib.sha256(data).digest()
    return b"\x00\x01" + b"\xff" * (k - 3 - len(t)) + b"\x00" + t


def main():
    ap = argparse.ArgumentParser(description="Sign homebrew.elf for the Store CDN update")
    ap.add_argument("elf", nargs="?", default=os.path.join(ROOT, "store", "homebrew.elf"))
    ap.add_argument("--key", default=os.path.join(ROOT, "keys", "rsa_priv.txt"))
    args = ap.parse_args()

    key = read_mbedtls_key(args.key)
    n, e, d = key["N"], key["E"], key["D"]
    k = (n.bit_length() + 7) // 8

    with open(args.elf, "rb") as f:
        data = f.read()
    em = pkcs1_v15_sha256(data, k)
    sig = pow(int.from_bytes(em, "big"), d, n).to_bytes(k, "big")

    # verify the way the console does: public key from the pkg's rsa.pub, signature parsed from hex
    pub = read_mbedtls_key(SHIPPED_PUB)
    if pub.get("N") != n:
        sys.exit("App Media-Assets/Media/rsa.pub is not this key's public half; consoles would reject the update")
    if pow(int.from_bytes(sig, "big"), pub["E"], pub["N"]).to_bytes(k, "big") != em:
        sys.exit("signature self-check failed")

    out_dir = os.path.dirname(os.path.abspath(args.elf))
    with open(args.elf + ".sig", "w", newline="") as f:
        for i, b in enumerate(sig):
            f.write("%02X%s" % (b, "\r\n" if (i + 1) % 16 == 0 else " "))
    md5 = hashlib.md5(data).hexdigest()
    with open(os.path.join(out_dir, "remote.md5"), "w", newline="\n") as f:
        f.write(md5 + "\n")

    print(f"signed {args.elf} (md5 {md5})")
    print(f"upload homebrew.elf, homebrew.elf.sig, remote.md5 from {out_dir}")


if __name__ == "__main__":
    main()
