"""Provision a deployment-local RSA key without placing private material in Git."""

import secrets
import subprocess
from pathlib import Path


def _openssl(*arguments: str) -> None:
    try:
        result = subprocess.run(
            ["openssl", *arguments],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
            text=True,
            check=False,
        )
    except FileNotFoundError as error:
        raise RuntimeError(
            "OpenSSL is required to provision the Canary RSA key"
        ) from error
    if result.returncode:
        detail = (
            result.stderr.strip().splitlines()[-1]
            if result.stderr.strip()
            else "unknown error"
        )
        raise RuntimeError(f"OpenSSL could not provision the Canary RSA key: {detail}")


def ensure_rsa_key(private_key: Path, public_key: Path) -> bool:
    """Create one key per deployment and refresh its distributable public key."""
    if private_key.resolve() == public_key.resolve():
        raise ValueError("Canary RSA private and public key paths must differ")
    private_key.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    public_key.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    if private_key.is_symlink() or (
        private_key.exists() and not private_key.is_file()
    ):
        raise ValueError("Canary RSA private key must be a regular file")
    if public_key.is_symlink() or (
        public_key.exists() and not public_key.is_file()
    ):
        raise ValueError("Canary RSA public key must be a regular file")

    created = not private_key.exists()
    private_temporary = private_key.with_name(
        f".{private_key.name}.{secrets.token_hex(6)}.tmp"
    )
    public_temporary = public_key.with_name(
        f".{public_key.name}.{secrets.token_hex(6)}.tmp"
    )
    try:
        if created:
            _openssl(
                "genpkey",
                "-algorithm",
                "RSA",
                "-pkeyopt",
                "rsa_keygen_bits:1024",
                "-out",
                str(private_temporary),
            )
            private_temporary.chmod(0o600)
            private_temporary.replace(private_key)
        private_key.chmod(0o600)
        _openssl("pkey", "-in", str(private_key), "-check", "-noout")
        _openssl(
            "pkey",
            "-in",
            str(private_key),
            "-pubout",
            "-out",
            str(public_temporary),
        )
        public_temporary.chmod(0o644)
        public_temporary.replace(public_key)
    finally:
        private_temporary.unlink(missing_ok=True)
        public_temporary.unlink(missing_ok=True)
    return created
