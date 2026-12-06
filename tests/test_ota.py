"""Reconstructed OTA request generator for the authorized lab system."""
import argparse
import os
from pathlib import Path
from urllib.parse import urlsplit
from common import broker_args, connect, publish, close, sign
import base64


def main():
    p = argparse.ArgumentParser(description=__doc__)
    broker_args(p)
    p.add_argument('--device', choices=['esp32-node-01','esp32-node-02'], required=True)
    p.add_argument('--version', type=int, required=True)
    p.add_argument('--url', required=True, help='HTTPS URL of firmware on the local test server')
    p.add_argument('--firmware', type=Path, help='Original local binary used for signing')
    p.add_argument('--sign-key', help='Local OTA signing key path')
    p.add_argument('--openssl', default='openssl')
    p.add_argument('--case', choices=['fake-signature','signed','wrong-device','wrong-version','modified-after-signing'], required=True)
    p.add_argument('--signed-version', type=int, help='Original signed version for wrong-version case')
    a = p.parse_args()
    if a.version < 0 or urlsplit(a.url).scheme != 'https':
        p.error('Use a nonnegative version and HTTPS URL')
    if a.case == 'fake-signature':
        sig = base64.b64encode(os.urandom(64)).decode()
    else:
        if not a.firmware or not a.sign_key:
            p.error('--firmware and --sign-key are required for this case')
        signed_dev = a.device if a.case != 'wrong-device' else ('esp32-node-02' if a.device.endswith('01') else 'esp32-node-01')
        signed_ver = a.version
        if a.case == 'wrong-version':
            if a.signed_version is None or a.signed_version < 0 or a.signed_version == a.version:
                p.error('Provide a different nonnegative --signed-version')
            signed_ver = a.signed_version
        sig = sign(a.firmware.read_bytes() + f'|dev={signed_dev}|ver={signed_ver}'.encode(), a.sign_key, a.openssl)
    if a.case == 'modified-after-signing':
        input('Confirm that the isolated test server serves a modified COPY of the signed binary, not the original. Press Enter to proceed: ')
    print('WARNING: a valid higher-version signed request can install firmware. Use only the isolated lab and an intended device.')
    if input('Type SEND to transmit: ') != 'SEND':
        return
    c = connect(a)
    try:
        publish(c, f'thesis/{a.device}/cmd', {'ver': a.version, 'url': a.url, 'sig': sig})
        print('Request sent. Record actual firmware version and OTA result on Serial Monitor. No automatic PASS verdict.')
    finally:
        close(c)

if __name__ == '__main__':
    main()
