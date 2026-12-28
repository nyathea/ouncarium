/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SHA-256 with the CPU's own instructions, under Apple's name for it. Both hosts of
 * this port have them (host/port/host_cpu.cpp). */
#pragma once
#include <arm_neon.h>
#include <stdint.h>
#include <string.h>

#define CC_SHA256_DIGEST_LENGTH 32
typedef uint32_t CC_LONG;

__attribute__((target("sha2"))) static inline void ounce_sha256_block(
	uint32x4_t state[2], const uint8_t *data)
{
	static const uint32_t k[64] = {
		0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
		0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
		0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
		0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
		0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
		0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
		0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
		0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
		0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
		0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
		0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
	uint32x4_t w[4], abcd = state[0], efgh = state[1];
	for (int i = 0; i < 4; ++i)
		w[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(data + 16 * i)));
	for (int i = 0; i < 16; ++i) {
		const uint32x4_t sum = vaddq_u32(w[i & 3], vld1q_u32(k + 4 * i));
		const uint32x4_t before = abcd;
		abcd = vsha256hq_u32(abcd, efgh, sum);
		efgh = vsha256h2q_u32(efgh, before, sum);
		w[i & 3] = vsha256su1q_u32(vsha256su0q_u32(w[i & 3], w[(i + 1) & 3]),
			w[(i + 2) & 3], w[(i + 3) & 3]);
	}
	state[0] = vaddq_u32(state[0], abcd);
	state[1] = vaddq_u32(state[1], efgh);
}

static inline unsigned char *CC_SHA256(const void *data, CC_LONG size,
	unsigned char *digest)
{
	static const uint32_t start[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
		0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
	uint32x4_t state[2] = {vld1q_u32(start), vld1q_u32(start + 4)};
	const uint8_t *from = (const uint8_t *)data;
	CC_LONG left = size;
	for (; left >= 64; left -= 64, from += 64)
		ounce_sha256_block(state, from);
	uint8_t last[128] = {0};
	memcpy(last, from, left);
	last[left] = 0x80;
	const CC_LONG end = left < 56 ? 64 : 128;
	const uint64_t bits = (uint64_t)size * 8;
	for (int i = 0; i < 8; ++i)
		last[end - 1 - i] = (uint8_t)(bits >> (8 * i));
	for (CC_LONG at = 0; at < end; at += 64)
		ounce_sha256_block(state, last + at);
	vst1q_u8(digest, vrev32q_u8(vreinterpretq_u8_u32(state[0])));
	vst1q_u8(digest + 16, vrev32q_u8(vreinterpretq_u8_u32(state[1])));
	return digest;
}
