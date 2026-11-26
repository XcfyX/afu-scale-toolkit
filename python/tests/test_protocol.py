#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""纯 unittest，不依赖 bleak：python -m unittest discover -s tests"""

import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from afu_scale import (  # noqa: E402
    FrameError,
    build_frame,
    build_profile_frame,
    decode_adc,
    decode_history,
    decode_weight,
    gunit_kg,
    parse_frame,
)


def h(s: str) -> bytes:
    return bytes.fromhex(s)


# 全部来自真机抓包（AFU-WL-TZ-A1），最后一个来自官方测试向量
REAL_WEIGHT_7360 = "AC2980691F80020005400064000000000029D511"
REAL_WEIGHT_7390 = "AC29806920AC020005400064000000000029D51E"
REAL_ADC_ZEROS = "AC2902000000000001806920AC0000000029D617"
REAL_HISTORY = "AC29016AF7A2748069026600000000000029D80A"
REF_ADC_5805 = "AC290200020501D8018068E2C20000000029D60E"


class TestFrame(unittest.TestCase):
    def test_length(self):
        with self.assertRaises(FrameError):
            parse_frame(b"\xac\x29\x00")

    def test_bad_header(self):
        raw = bytearray(h(REAL_WEIGHT_7390))
        raw[0] = 0xAB
        with self.assertRaises(FrameError):
            parse_frame(bytes(raw))

    def test_bad_checksum(self):
        raw = bytearray(h(REAL_WEIGHT_7390))
        raw[19] ^= 0x01
        with self.assertRaises(FrameError):
            parse_frame(bytes(raw))

    def test_error_frame_rejected(self):
        raw = bytearray(h(REAL_WEIGHT_7390))
        raw[1] |= 0x80
        with self.assertRaises(FrameError):
            parse_frame(bytes(raw))

    def test_packet_type(self):
        f = parse_frame(h(REAL_WEIGHT_7390))
        self.assertTrue(f.is_weight)
        self.assertFalse(f.is_adc)

    def test_group_bits(self):
        f = parse_frame(h(REAL_WEIGHT_7390))
        self.assertEqual(f.group, 0)


class TestWeight(unittest.TestCase):
    def test_7360(self):
        w = decode_weight(parse_frame(h(REAL_WEIGHT_7360)))
        self.assertEqual(w.grams, 73600)
        self.assertAlmostEqual(w.weight_kg, 73.6)
        self.assertTrue(w.stable)
        self.assertEqual(w.kg_division, 2)

    def test_7390(self):
        w = decode_weight(parse_frame(h(REAL_WEIGHT_7390)))
        self.assertEqual(w.grams, 73900)
        self.assertAlmostEqual(w.weight_kg, 73.9)

    def test_gram_field_is_18bit(self):
        """grams 是 18 位（最大 262143），绝不能用 16 位存 —— 73.6kg 会被截成 8.05kg。"""
        w = decode_weight(parse_frame(h(REAL_WEIGHT_7360)))
        self.assertGreater(w.grams, 65535)

    def test_empty_weight(self):
        f = parse_frame(build_frame(0xD5, bytes(16), seq=0x29))
        w = decode_weight(f)
        self.assertEqual(w.grams, 0)
        self.assertAlmostEqual(w.weight_kg, 0.0)
        self.assertFalse(w.stable)


class TestAdc(unittest.TestCase):
    def test_reference_vector(self):
        """官方测试向量：adcs=[517,472]，体重 58.05。"""
        a = decode_adc(parse_frame(h(REF_ADC_5805)))
        self.assertEqual(a.count, 2)
        self.assertEqual(a.adcs, [517.0, 472.0])
        self.assertIsNotNone(a.weight)
        self.assertAlmostEqual(a.weight.weight_kg, 58.05)
        self.assertEqual(a.mode, 1)

    def test_real_zeros_with_weight(self):
        """电极没接触时 adcs 全 0，但体重字段仍然有效。"""
        a = decode_adc(parse_frame(h(REAL_ADC_ZEROS)))
        self.assertEqual(a.raw, [0, 0])
        self.assertEqual(a.adcs, [0.0, 0.0])
        self.assertFalse(a.has_impedance)
        self.assertAlmostEqual(a.weight.weight_kg, 73.9)

    def test_reserved_byte_skipped(self):
        """payload[2] 是保留字节。若从 payload[2] 开始读会整体错一位（517 变 2）。"""
        a = decode_adc(parse_frame(h(REF_ADC_5805)))
        self.assertNotEqual(a.raw[0], 2)

    def test_bad_count(self):
        raw = bytearray(h(REF_ADC_5805))
        raw[2] = 9
        raw[19] = sum(raw[2:19]) & 0x1F
        with self.assertRaises(FrameError):
            decode_adc(parse_frame(bytes(raw)))


class TestHistory(unittest.TestCase):
    def test_real_history(self):
        e = decode_history(parse_frame(h(REAL_HISTORY)))
        self.assertEqual(e["device_type"], 0x29)
        self.assertEqual(e["history_type"], 1)
        self.assertAlmostEqual(e["weight"].weight_kg, 66.15)
        self.assertGreater(e["timestamp"], 1_700_000_000)


class TestHandshake(unittest.TestCase):
    def test_byte_exact(self):
        """必须和真机抓到的握手帧逐字节一致。"""
        frame = build_profile_frame(
            epoch=0x6B081C3B, tz_offset_minutes=480,
            height_cm=174, age=25, sex_male=True,
        )
        self.assertEqual(frame.hex().upper(), "AC276B081C3B200001AE0000190100000300D086")

    def test_female_uses_2(self):
        f = build_profile_frame(epoch=1, height_cm=160, age=30, sex_male=False)
        self.assertEqual(f[13], 2)

    def test_flags_at_16(self):
        f = build_profile_frame(epoch=1, height_cm=160, age=30, sex_male=True)
        self.assertEqual(f[16], 0x03)
        self.assertEqual(f[18], 0xD0)

    def test_checksum_is_full_byte_sum(self):
        f = build_profile_frame(epoch=1, height_cm=160, age=30, sex_male=True)
        self.assertEqual(f[19], sum(f[2:19]) & 0xFF)


class TestGunit(unittest.TestCase):
    def test_005_step(self):
        """division=2 是 0.05kg 刻度，73600g 必须正好落在刻度上。"""
        self.assertAlmostEqual(gunit_kg(73600, 2), 73.6)
        self.assertAlmostEqual(gunit_kg(73612, 2), 73.6)

    def test_one_decimal(self):
        self.assertAlmostEqual(gunit_kg(73600, 3), 73.6)

    def test_monotonic(self):
        prev = -1.0
        for g in range(60000, 100000, 500):
            v = gunit_kg(g, 2)
            self.assertGreaterEqual(v, prev)
            prev = v


if __name__ == "__main__":
    unittest.main(verbosity=2)
