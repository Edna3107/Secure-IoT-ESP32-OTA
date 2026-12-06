"""Reconstructed MQTT 5 ACL subscribe/delivery test for Node 2."""
import argparse
import threading
import uuid
import paho.mqtt.client as mqtt
from common import broker_args, connect, publish, close


def main():
    p = argparse.ArgumentParser(description=__doc__)
    broker_args(p)
    p.add_argument('--manager-cert', required=True)
    p.add_argument('--manager-key', required=True)
    a = p.parse_args()
    topics = ['thesis/esp32-node-02/cmd', 'thesis/esp32-node-01/cmd']
    received = set()
    ack = threading.Event()
    lock = threading.Lock()
    # Deliberately not an OTA command: no URL/version/signature.
    marker = 'acl-probe-' + uuid.uuid4().hex
    def on_message(client, userdata, message):
        if message.payload.decode(errors='replace') == marker:
            with lock:
                received.add(message.topic)
    def on_subscribe(client, userdata, mid, reasons, properties):
        print('SUBACK:', mid, [str(r) for r in reasons]); ack.set()
    subscriber = connect(a, protocol=mqtt.MQTTv5, on_message=on_message, on_subscribe=on_subscribe)
    manager = None
    try:
        manager = connect(a, a.manager_cert, a.manager_key, mqtt.MQTTv5)
        for topic in topics:
            ack.clear(); subscriber.subscribe(topic, qos=1)
            if not ack.wait(5):
                raise RuntimeError('No SUBACK')
        for topic in [topics[0], topics[1], topics[0]]:
            with lock:
                received.discard(topic)
            publish(manager, topic, marker)
            threading.Event().wait(3)
            with lock:
                print(topic, 'received:', topic in received)
        print('Expected: True, False, True. Compare the actual observations; do not infer delivery from SUBACK alone.')
    finally:
        if manager is not None:
            close(manager)
        close(subscriber)

if __name__ == '__main__':
    main()
