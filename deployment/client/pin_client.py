"""Create a host-specific OTClient game.lua from a verified deployment public key."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess


def pin(source: Path, public: Path, host: str, expected: str) -> str:
    if not re.fullmatch(r"[A-Za-z0-9:/._-]{1,240}", host):
        raise ValueError("Use the exact login URL or server name from the server field")
    pem = public.read_bytes()
    if not pem.startswith(b"-----BEGIN PUBLIC KEY-----") or b"PRIVATE" in pem:
        raise ValueError("Only an exported public PEM is accepted")
    der = subprocess.check_output(
        ["openssl", "pkey", "-pubin", "-outform", "DER"], input=pem
    )
    if hashlib.sha256(der).hexdigest() != expected.lower():
        raise ValueError("Public key fingerprint does not match the trusted release")
    text = subprocess.check_output(
        ["openssl", "rsa", "-pubin", "-text", "-modulus", "-noout"], input=pem
    ).decode("ascii")
    match = re.search(r"(?m)^Modulus=([A-Fa-f0-9]+)", text)
    if not match or not re.search(r"(?m)^Exponent: 65537\b", text):
        raise ValueError("Expected an RSA public key with exponent 65537")
    modulus = int(match[1], 16)
    if modulus.bit_length() != 1024:
        raise ValueError("This OTClient protocol requires a 128-byte RSA block")
    original = source.read_text(encoding="utf-8")
    anchor = "function g_game.chooseRsa(host)\n"
    if original.count(anchor) != 1 or "canaryPinnedRsa" in original:
        raise ValueError("Expected an unmodified OTClient 4.2 chooseRsa function")
    replacement = f"""local canaryPinnedRsa = '{modulus}'

function g_game.chooseRsa(host)
    if host == {json.dumps(host)} then
        if G.currentRsa == CIPSOFT_RSA then
            g_game.setCustomOs(-1)
        end
        g_game.setRsa(canaryPinnedRsa)
        return
    end
    if G.currentRsa == canaryPinnedRsa then
        g_game.setRsa(OTSERV_RSA)
    end
"""
    return original.replace(anchor, replacement)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("source", type=Path)
    cli.add_argument("public", type=Path)
    cli.add_argument("host")
    cli.add_argument("fingerprint")
    cli.add_argument("output", type=Path)
    args = cli.parse_args()
    content = pin(args.source, args.public, args.host, args.fingerprint)
    with args.output.open("x", encoding="utf-8", newline="\n") as stream:
        stream.write(content)
