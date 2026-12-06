"""Reconstructed HTTPS/mTLS test helpers for the local authorized lab."""
import argparse
import http.client
import http.server
import ssl


def main():
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest='mode', required=True)
    head = sub.add_parser('head', help='Check access with or without a client certificate')
    head.add_argument('--host', required=True)
    head.add_argument('--port', type=int, default=8443)
    head.add_argument('--ca', required=True)
    head.add_argument('--cert')
    head.add_argument('--key')
    head.add_argument('--path', required=True)
    serve = sub.add_parser('serve', help='Test HTTPS server identity; always returns 403 and never serves firmware')
    serve.add_argument('--bind', required=True, help='Local lab interface IP')
    serve.add_argument('--port', type=int, default=8444)
    serve.add_argument('--cert', required=True)
    serve.add_argument('--key', required=True)
    serve.add_argument('--client-ca', required=True)
    a = p.parse_args()
    if a.mode == 'head':
        if bool(a.cert) != bool(a.key):
            p.error('Supply both --cert and --key, or neither')
        ctx = ssl.create_default_context(cafile=a.ca)
        if a.cert:
            ctx.load_cert_chain(a.cert, a.key)
        c = http.client.HTTPSConnection(a.host, a.port, context=ctx, timeout=10)
        try:
            c.request('HEAD', a.path)
            r = c.getresponse(); print('HTTP', r.status, r.reason)
        except (OSError, http.client.HTTPException) as exc:
            print('Connection/HTTP error:', repr(exc))
        finally:
            c.close()
    else:
        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                print('GET received after TLS:', self.connection.version(), self.path, flush=True)
                self.send_error(403, 'Test only; no firmware')
            do_HEAD = do_GET
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        ctx.load_cert_chain(a.cert, a.key)
        ctx.load_verify_locations(a.client_ca)
        ctx.verify_mode = ssl.CERT_REQUIRED
        with http.server.ThreadingHTTPServer((a.bind, a.port), Handler) as server:
            server.socket = ctx.wrap_socket(server.socket, server_side=True)
            print('Test HTTPS server; no firmware is served. Ctrl+C to stop.')
            try:
                server.serve_forever()
            except KeyboardInterrupt:
                pass

if __name__ == '__main__':
    main()
