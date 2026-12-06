"""Reconstructed replay test; observe actual Node 2 Serial Monitor results."""
import argparse
import time
from common import broker_args, connect, publish, close, sign


def main():
    p = argparse.ArgumentParser(description=__doc__)
    broker_args(p)
    p.add_argument('--sign-key', required=True, help='Local fan signing key path')
    p.add_argument('--openssl', default='openssl')
    p.add_argument('--case', choices=['within', 'reboot', 'expired'], required=True)
    p.add_argument('--fan', type=int, choices=[0,1], default=0)
    a = p.parse_args()
    dev = 'esp32-node-02'
    topic = f'thesis/{dev}/ctrl'
    ts = int(time.time())
    payload = {'fan': a.fan, 'ts': ts, 'sig': sign(f'ctrl|dev={dev}|fan={a.fan}|ts={ts}'.encode(), a.sign_key, a.openssl)}
    c = connect(a)
    try:
        publish(c, topic, payload)
        print('Original command sent; confirm acceptance in Serial Monitor.')
        if a.case == 'within':
            time.sleep(11)
        elif a.case == 'expired':
            time.sleep(76)
        else:
            input('Power-cycle Node 2, wait for MQTT reconnect, then press Enter within 60 s of the original timestamp: ')
        age = int(time.time()) - ts
        if a.case != 'expired' and age > 60:
            raise SystemExit('Time window exceeded; rerun for a valid test.')
        publish(c, topic, payload)
        print(f'Identical command resent, age={age}s. Check rejection reason in Serial Monitor; this script does not assert device PASS.')
    finally:
        close(c)

if __name__ == '__main__':
    main()
