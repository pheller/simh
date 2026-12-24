#!/usr/bin/env python3
"""Tests for line3705.py: python3 test_line3705.py"""
import random
import unittest

from line3705 import Bridge, Decoder3705, encode

RR = bytes.fromhex('c111')
IFRAME = bytes.fromhex('c100') + b'\x2c\x00\x01\x02'            # no poll or final bit
IFINAL = bytes.fromhex('c132') + b'\x2c\x00\x01\x02'


def card(*frames):
    return b''.join(len(f).to_bytes(2, 'big') + f for f in frames)


class To3705(unittest.TestCase):
    def test_poll_as_the_3705_writes_it(self):
        self.assertEqual(Bridge().to_series1(bytes.fromhex('7ec111470f7e')), bytes.fromhex('0002c111'))
        self.assertEqual(Bridge().to_3705(bytes.fromhex('0002c111')), bytes.fromhex('7ec111470f7e'))

    def test_answer_is_held_until_the_final_bit(self):
        b = Bridge()
        self.assertEqual(b.to_3705(card(IFRAME)), b'')
        self.assertEqual(b.to_3705(card(IFRAME, IFINAL)), encode(IFRAME) * 2 + encode(IFINAL))
        self.assertEqual(b.to_3705(card(RR)), encode(RR))

    def test_poll_drops_an_unfinished_answer(self):
        b = Bridge()
        b.to_3705(card(IFRAME))
        b.to_series1(encode(IFRAME))                            # not a poll
        self.assertEqual(b.answer, encode(IFRAME))
        b.to_series1(encode(RR))
        self.assertEqual(b.to_3705(card(RR)), encode(RR))


class ToSeries1(unittest.TestCase):
    def test_several_frames_and_filler(self):
        data = b'\x00\x7e\x7e' + encode(IFRAME)[1:] + b'\xaa' + encode(IFRAME) + b'\x7e' + encode(RR)
        self.assertEqual(Bridge().to_series1(data), card(IFRAME, IFRAME, RR))

    def test_one_flag_between_frames(self):
        self.assertEqual(Bridge().to_series1(encode(IFRAME) + encode(RR)[1:]), card(IFRAME, RR))

    def test_data_ending_like_the_marker(self):
        for tail in (b'\x47', b'\x47\x0f', b'\x7e', b'\x00', b'\x7e\x7e'):
            self.assertEqual(Decoder3705().feed(encode(IFRAME + tail)), [IFRAME + tail])

    def test_noise_shorter_than_a_frame(self):
        self.assertEqual(Decoder3705().feed(b'\x7e\xc1\x47\x0f\x7e' + encode(RR)), [RR])


class Pieces(unittest.TestCase):
    def test_any_split(self):
        rnd = random.Random(3705)
        for _ in range(500):
            frames = [bytes([0xC1, rnd.randrange(256)]) + bytes(rnd.choices(b'\x00\x47\x0f\x55\xaa\xff', k=rnd.randrange(300)))
                      for _ in range(rnd.randrange(1, 5))]
            for wire, feed, want in (
                    (b''.join(map(encode, frames)), Bridge().to_series1, card(*frames)),
                    (card(*frames, RR), Bridge().to_3705, b''.join(map(encode, frames + [RR])))):
                got = b''
                while wire:
                    n = rnd.randrange(1, 40)
                    got, wire = got + feed(wire[:n]), wire[n:]
                self.assertEqual(got, want)


if __name__ == '__main__':
    unittest.main()
