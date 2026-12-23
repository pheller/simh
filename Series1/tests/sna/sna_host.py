#!/usr/bin/env python3
"""Small SNA test host for the Series/1 SDLC card.

It connects to a simulator that waits with "attach sdlc <port>" and acts as the
primary SDLC station and the host's control point (SSCP) for one PU type 2:

    SNRM until the Series/1 answers UA, ACTPU, ACTLU for LU 1, then polling.

Every frame is printed: seconds, > sent or < received, station address, control
field (* is the poll/final bit), and the information field in hexadecimal.
It is not a mainframe: there are no applications behind it.

    python3 sna_host.py 2400 [--station C1] [--wait 120] [--poll 10]
"""
import argparse
import select
import socket
import sys
import time

UNNUMBERED = {0x93: 'SNRM', 0x73: 'UA', 0x53: 'DISC', 0x1F: 'DM', 0xBF: 'XID',
              0x97: 'FRMR', 0xF3: 'TEST'}


def control_name(c):
    final = '*' if c & 0x10 else ''
    if c & 3 == 3:
        return UNNUMBERED.get(c | 0x10, 'U-%02X' % c) + final
    if c & 1:
        return '%s%d%s' % (('RR', 'RNR', 'REJ', 'S?')[c >> 2 & 3], c >> 5, final)
    return 'I s%d r%d%s' % (c >> 1 & 7, c >> 5, final)


class Host:
    def __init__(self, port, station, wait):
        self.station = station
        self.start = time.time()
        self.pending = b''
        self.ns = self.nr = 0           # next frame to send, next expected
        self.queue = []                 # information fields not yet acknowledged
        self.received = []
        self.sequence = {}
        while True:
            try:
                self.sock = socket.create_connection(('127.0.0.1', port), 2)
                self.sock.settimeout(None)
                return
            except OSError:
                if time.time() - self.start > wait:
                    raise
                time.sleep(.2)

    def log(self, direction, frame):
        print('%7.2f %s %02X %-9s %s' % (time.time() - self.start, direction, frame[0],
              control_name(frame[1]), frame[2:].hex(' ')), flush=True)

    # The simulator puts two bytes of length before each frame and sends no FCS.
    def send(self, control, info=b''):
        frame = bytes([self.station, control]) + info
        self.log('>', frame)
        self.sock.sendall(len(frame).to_bytes(2, 'big') + frame)

    def receive(self, timeout):
        end = time.time() + timeout
        while True:
            size = int.from_bytes(self.pending[:2], 'big') + 2
            if len(self.pending) >= max(size, 4):
                frame, self.pending = self.pending[2:size], self.pending[size:]
                self.log('<', frame)
                return frame
            if not select.select([self.sock], [], [], max(0, end - time.time()))[0]:
                return None
            data = self.sock.recv(4096)
            if not data:
                sys.exit('the line dropped')
            self.pending += data

    def activate_link(self, wait):
        end = time.time() + wait
        while time.time() < end:
            self.send(0x93)
            frame = self.receive(1)
            if frame and frame[1] | 0x10 == 0x73:
                self.ns = self.nr = 0
                return True
        return False

    def poll(self):
        """Send one queued frame, or RR, with the poll bit; take frames up to the final bit."""
        sent = bool(self.queue)
        if sent:
            self.send(self.nr << 5 | 0x10 | self.ns << 1, self.queue[0])
        else:
            self.send(self.nr << 5 | 0x11)
        while True:
            frame = self.receive(3)
            if frame is None:
                return
            c = frame[1]
            if not c & 1 and c >> 1 & 7 == self.nr:
                self.nr = self.nr + 1 & 7
                self.received.append(frame[2:])
            if c & 3 != 3 and sent and c >> 5 == (self.ns + 1 & 7):
                self.ns = self.ns + 1 & 7
                self.queue.pop(0)
                sent = False
            if c & 0x10:
                return

    def request(self, name, lu, ru, timeout=20):
        """Session control request from the SSCP to the PU (lu 0) or an LU, expedited flow (FID2)."""
        n = self.sequence[lu] = self.sequence.get(lu, 0) + 1
        self.queue.append(bytes([0x2D, 0, lu, 0]) + n.to_bytes(2, 'big') + b'\x6b\x80\x00' + ru)
        seen, end = len(self.received), time.time() + timeout
        while time.time() < end:
            self.poll()
            for r in self.received[seen:]:
                if len(r) > 9 and r[6] & 0x80 and r[3] == lu:
                    bad = r[7] & 0x10
                    print('%s: %s response, %s' % (name, 'negative' if bad else 'positive', r[9:].hex(' ')))
                    return not bad
            time.sleep(.1)
        print('%s: no response' % name)
        return False


def main():
    p = argparse.ArgumentParser(description='SNA test host for the Series/1 SDLC card')
    p.add_argument('port', type=int)
    p.add_argument('--station', default='C1', help='SDLC station address, hexadecimal (C1)')
    p.add_argument('--wait', type=float, default=120, help='seconds to wait for the Series/1 (120)')
    p.add_argument('--poll', type=float, default=10, help='seconds to keep polling at the end (10)')
    a = p.parse_args()
    host = Host(a.port, int(a.station, 16), a.wait)
    if not host.activate_link(a.wait):
        sys.exit('the Series/1 did not answer')
    print('link: active')
    ok = host.request('ACTPU', 0, bytes.fromhex('110101050000000001'))
    ok = ok and host.request('ACTLU', 1, bytes.fromhex('0d0101'))
    end = time.time() + a.poll
    while ok and time.time() < end:
        host.poll()
        time.sleep(.3)
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
