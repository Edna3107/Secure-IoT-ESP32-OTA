"""Shared helpers for the local, authorized ESP32 test environment."""
import argparse
import base64
import json
import ssl
import subprocess
from pathlib import Path
import paho.mqtt.client as mqtt


def broker_args(parser):
    parser.add_argument('--host', required=True)
    parser.add_argument('--port', type=int, default=8885)
    parser.add_argument('--ca', required=True)
    parser.add_argument('--cert', required=True)
    parser.add_argument('--key', required=True, help='Path to local client private key; never commit it')


def connect(args, cert=None, key=None, protocol=mqtt.MQTTv311, on_message=None, on_subscribe=None):
    import threading
    ready = threading.Event()
    status = []
    c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, protocol=protocol)
    def connected(client, userdata, flags, reason_code, properties):
        status.append(reason_code)
        ready.set()
    c.on_connect = connected
    c.on_message = on_message
    c.on_subscribe = on_subscribe
    c.tls_set(ca_certs=args.ca, certfile=cert or args.cert, keyfile=key or args.key, tls_version=ssl.PROTOCOL_TLS_CLIENT)
    c.connect(args.host, args.port, 30)
    c.loop_start()
    if not ready.wait(10) or status[0].is_failure:
        c.disconnect(); c.loop_stop()
        raise RuntimeError(f'MQTT connect failed: {status}')
    return c


def publish(c, topic, payload):
    info = c.publish(topic, json.dumps(payload) if isinstance(payload, dict) else payload, qos=1, retain=False)
    info.wait_for_publish(timeout=10)
    if not info.is_published():
        raise RuntimeError('Publish not acknowledged')


def close(c):
    c.disconnect(); c.loop_stop()


def sign(data, path, openssl='openssl'):
    result = subprocess.run([openssl, 'dgst', '-sha256', '-sign', str(path)], input=data, capture_output=True, check=True)
    return base64.b64encode(result.stdout).decode('ascii')
