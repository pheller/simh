#!/usr/bin/env python3
"""Small SNA test host for the Series/1 SDLC card.

It connects to a simulator that waits with "attach sdlc <port>" and acts as the
primary SDLC station and the host's control point (SSCP) for one PU type 2:

    SNRM until the Series/1 answers UA, ACTPU, ACTLU for LU 1, then polling.

When a program on LU 1 asks for a session (INIT-SELF), the host starts one (BIND,
SDT), answers each message with "YOU SENT: " and the text, and ends the session when
the program asks for it (RSHUTD or TERM-SELF, then UNBIND).

Every frame is printed: seconds, > sent or < received, station address, control
field (* is the poll/final bit), and the information field in hexadecimal.
It is not a mainframe: that echo is the only application behind it.

    python3 sna_host.py 2400 [--station C1] [--wait 120] [--poll 10]

EXPERIMENTAL: with --line3705 it acts as a line of the IBM 3705 emulator instead: it
waits for a connection on the port, and uses that emulator's frame format. This is to
test line3705.py, or the emulator's own 3274 (which needs --lu 2).
"""
import argparse
import select
import socket
import sys
import time

from line3705 import Decoder3705, encode

# Session parameters, SC34-0773 figure 13-3: profiles 3 and 3, chains, brackets,
# half-duplex flip-flop with the secondary sending first, 256-byte RUs, no pacing.
BIND = (bytes.fromhex('31 01 03 03 b1 b1 30 80 00 00 85 85 00 00 00') + bytes(12)
        + b'\x04' + 'ECHO'.encode('cp037') + b'\0')
PRIMARY_LU = 2                          # the host's own address on the session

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
    def __init__(self, port, station, wait, line3705=False):
        self.station = station
        self.line3705 = Decoder3705() if line3705 else None
        self.frames = []
        self.start = time.time()
        self.pending = b''
        self.ns = self.nr = 0           # next frame to send, next expected
        self.queue = []                 # information fields not yet acknowledged
        self.received = []
        self.sequence = {}
        self.sessions = 0
        if line3705:
            with socket.create_server(('127.0.0.1', port)) as server:
                server.settimeout(wait)
                self.sock = server.accept()[0]
                self.sock.settimeout(None)
            return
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
        self.sock.sendall(encode(frame) if self.line3705 else len(frame).to_bytes(2, 'big') + frame)

    def receive(self, timeout):
        end = time.time() + timeout
        while True:
            if self.frames:
                frame = self.frames.pop(0)
                self.log('<', frame)
                return frame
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
            if self.line3705:
                self.frames += self.line3705.feed(data)
            else:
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

    def transmit(self, lu, origin, number, rh, ru, expedited=False):
        """Queue one FID2 PIU: transmission header, request/response header, RU."""
        self.queue.append(bytes([0x2D if expedited else 0x2C, 0, lu, origin])
                          + number.to_bytes(2, 'big') + bytes.fromhex(rh) + ru)

    def respond(self, piu, ru=b''):
        """Positive response to a request, on the flow and with the number it came with."""
        rh = bytes([piu[6] | 0x83, piu[7] & 0xA0, 0]).hex()
        self.transmit(piu[3], piu[2], int.from_bytes(piu[4:6], 'big'), rh, ru, piu[0] & 1)

    def request(self, name, lu, ru, origin=0, timeout=20):
        """Session control request, expedited flow; True for a positive response."""
        n = self.sequence[lu, origin] = self.sequence.get((lu, origin), 0) + 1
        self.transmit(lu, origin, n, '6b8000', ru, True)
        end = time.time() + timeout
        while time.time() < end:
            self.poll()
            for r in self.received:
                if len(r) > 9 and r[6] & 0x80 and r[2:4] == bytes([origin, lu]) and r[0] & 1:
                    self.received.remove(r)
                    bad = r[7] & 0x10
                    print('%s: %s response, %s' % (name, 'negative' if bad else 'positive', r[9:].hex(' ')))
                    return not bad
            time.sleep(.1)
        print('%s: no response' % name)
        return False

    def start_session(self, lu):
        self.data_sent, self.text = 0, b''
        ok = self.request('BIND', lu, BIND, PRIMARY_LU) and self.request('SDT', lu, b'\xa0', PRIMARY_LU)
        print('session: %s' % ('started' if ok else 'failed'))

    def end_session(self, lu):
        self.request('UNBIND', lu, b'\x32\x01', PRIMARY_LU)
        self.sessions += 1
        print('session: ended')

    def handle(self, piu):
        if len(piu) < 9:
            return
        if piu[6] & 0x80:                       # a response to our data
            if piu[7] & 0x10:
                print('LU %d rejected our message, sense %s' % (piu[3], piu[9:].hex()))
            return
        lu, ru, category = piu[3], piu[9:], piu[6] & 0x60
        if piu[2] == 0:                         # to the SSCP
            name = {b'\x01\x06\x81': 'INIT-SELF', b'\x01\x06\x83': 'TERM-SELF'}.get(ru[:3])
            print('%s from LU %d' % (name or 'request ' + ru.hex(' '), lu))
            self.respond(piu, ru[:3])
            if name == 'INIT-SELF':
                self.start_session(lu)
            elif name == 'TERM-SELF':
                self.end_session(lu)
        elif category:                          # session or data flow control
            print('%s from LU %d' % ({0x84: 'CHASE', 0xC2: 'RSHUTD'}.get(ru[0], 'request ' + ru.hex(' ')), lu))
            self.respond(piu, ru[:1])
            if ru[0] == 0xC2:
                self.end_session(lu)
        else:
            self.text += ru
            if piu[7] & 0x90 == 0x80:           # a definite response is asked for
                self.respond(piu)
            if not piu[6] & 1:                  # not the end of the chain
                return
            text, self.text = self.text, b''
            if not text:                        # only hands us the turn, before RSHUTD
                return
            print('LU %d sent: %s' % (lu, text.decode('cp037')))
            if piu[8] & 0x20:                   # our turn to send
                self.data_sent += 1
                reply = 'YOU SENT: '.encode('cp037') + text[:180]
                self.transmit(lu, PRIMARY_LU, self.data_sent, '039020', reply)


def main():
    p = argparse.ArgumentParser(description='SNA test host for the Series/1 SDLC card')
    p.add_argument('port', type=int)
    p.add_argument('--station', default='C1', help='SDLC station address, hexadecimal (C1)')
    p.add_argument('--wait', type=float, default=120, help='seconds to wait for the Series/1 (120)')
    p.add_argument('--poll', type=float, default=10, help='seconds to keep polling at the end (10)')
    p.add_argument('--lu', type=int, default=1, help='logical unit to activate (1)')
    p.add_argument('--line3705', action='store_true', help='EXPERIMENTAL: act as a 3705 emulator line')
    a = p.parse_args()
    host = Host(a.port, int(a.station, 16), a.wait, a.line3705)
    if not host.activate_link(a.wait):
        sys.exit('the Series/1 did not answer')
    print('link: active')
    ok = host.request('ACTPU', 0, bytes.fromhex('110101050000000001'))
    ok = ok and host.request('ACTLU', a.lu, bytes.fromhex('0d0101'))
    end = time.time() + a.poll
    while ok and time.time() < end:
        host.poll()
        while host.received:
            host.handle(host.received.pop(0))
        time.sleep(.1)
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
