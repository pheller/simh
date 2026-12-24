#!/usr/bin/env python3
"""EXPERIMENTAL: join the Series/1 SDLC card to a line of the IBM 3705 emulator.

The 3705 emulator (github.com/snhstq/IBM3705_R5) runs IBM's NCP for a mainframe on
Hercules. This program takes the place of its 3274 on one half-duplex line and passes
frames to and from a Series/1 that waits with "attach sdlc <port>":

    python3 line3705.py localhost:2400 localhost:37520

The 3705 waits on port 37520 for line 20, 37521 for line 21, and so on.

Frames on the two connections:

    Series/1    length (2 bytes, high first), address, control, information
    3705        7E, address, control, information, 47 0F 7E

47 0F stands in for the frame check sequence. Nothing marks those bytes in the
information field, so data with 47 0F 7E in it is cut short there. The 3705 emulator and
its 3274 do the same, and this program can only warn about it.

--log prints the frames. Not tried with a real NCP yet.
"""
import argparse
import select
import socket
import sys
import time

END = b'\x47\x0f\x7e'
FILL = b'\x7e\x00\xaa'                  # flags and modem clocking before a frame
POLL_FINAL = 0x10


def encode(frame):
    return b'\x7e' + frame + END


class Decoder3705:
    """Takes bytes as they arrive from a 3705 line and gives back whole frames."""

    def __init__(self):
        self.data = b''

    def feed(self, data):
        self.data += data
        frames = []
        while True:
            self.data = self.data.lstrip(FILL)
            end = self.data.find(END)
            if end < 0:
                return frames
            if end >= 2:                # shorter is not a frame
                frames.append(self.data[:end])
            self.data = self.data[end + len(END):]


class DecoderSeries1:
    """The same for the Series/1 card's connection."""

    def __init__(self):
        self.data = b''

    def feed(self, data):
        self.data += data
        frames = []
        while len(self.data) >= 2:
            end = 2 + int.from_bytes(self.data[:2], 'big')
            if len(self.data) < end:
                break
            if end >= 4:
                frames.append(self.data[2:end])
            self.data = self.data[end:]
        return frames


class Bridge:
    """Frame by frame to the Series/1; a whole answer at a time to the 3705."""

    def __init__(self, log=None):
        self.log = log or (lambda direction, frame: None)
        self.from_3705 = Decoder3705()
        self.from_series1 = DecoderSeries1()
        self.answer = b''

    def to_series1(self, data):
        out = b''
        for frame in self.from_3705.feed(data):
            self.log('>', frame)
            if frame[1] & POLL_FINAL:
                self.answer = b''       # a new poll: an unfinished answer is out of date
            out += len(frame).to_bytes(2, 'big') + frame
        return out

    def to_3705(self, data):
        out = b''
        for frame in self.from_series1.feed(data):
            self.log('<', frame)
            if END in frame:
                print('warning: 47 0F 7E in the data, the 3705 will cut this frame short', flush=True)
            self.answer += encode(frame)
            if frame[1] & POLL_FINAL:
                out += self.answer
                self.answer = b''
        return out


def address(text):
    host, _, port = text.rpartition(':')
    return host or 'localhost', int(port)


def connect(name, where):
    print('waiting for the %s at %s:%d' % ((name,) + where), flush=True)
    while True:
        try:
            s = socket.create_connection(where, 5)
            s.settimeout(None)
            s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            print('connected to the %s' % name, flush=True)
            return s
        except OSError:
            time.sleep(1)


def run(series1, line, log):
    """Pass frames until either connection ends. Returns the name of the one that did."""
    bridge = Bridge(log)
    while True:
        for s in select.select([series1, line], [], [])[0]:
            name = 'Series/1' if s is series1 else '3705'
            try:
                data = s.recv(65536)
                if not data:
                    return name
                if s is line:
                    series1.sendall(bridge.to_series1(data))
                else:
                    line.sendall(bridge.to_3705(data))
            except OSError:
                return name


def main():
    p = argparse.ArgumentParser(description='EXPERIMENTAL: Series/1 SDLC card to IBM 3705 emulator line')
    p.add_argument('series1', type=address, help='host:port where the Series/1 waits')
    p.add_argument('line', type=address, help='host:port of the 3705 line (37520 for line 20)')
    p.add_argument('--log', action='store_true', help='print the frames, > to the Series/1, < from it')
    a = p.parse_args()

    def log(direction, frame):
        if a.log:
            print(time.strftime('%H:%M:%S'), direction, frame.hex(' '), flush=True)

    while True:
        # The Series/1 first: the 3705 takes a connection to mean that a station is there.
        series1 = connect('Series/1', a.series1)
        line = connect('3705', a.line)
        print('the %s connection ended' % run(series1, line, log), flush=True)
        series1.close()
        line.close()
        time.sleep(1)


if __name__ == '__main__':
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(0)
