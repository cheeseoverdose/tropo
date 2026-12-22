// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Kerchunk Deck Authors
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
//
// Reed-Solomon codec, written from the textbook algorithms: syndromes, Berlekamp-Massey started from the erasure
// locator, Chien search and Forney's formula. Tables are built on first use (no static RAM cost until then).
#include "tl_rs.h"
#include <string.h>
#include <stdbool.h>

#define NN 255
#define A0 NN		// log of zero

static uint8_t alpha_to[256];	// alpha^i
static uint8_t index_of[256];	// log_alpha(x); index_of[0] = A0
static bool tables;

static void build_tables(void)
{
	unsigned x = 1;
	for (unsigned i = 0; i < NN; i++) {
		alpha_to[i] = (uint8_t)x;
		index_of[x] = (uint8_t)i;
		x <<= 1;
		if (x & 0x100)
			x ^= 0x11D;
	}
	alpha_to[NN] = 0;
	index_of[0] = A0;
	tables = true;
}

static inline unsigned modnn(unsigned x)
{
	while (x >= NN) {
		x -= NN;
		x = (x >> 8) + (x & NN);
	}
	return x;
}

static inline uint8_t gmul(uint8_t a, uint8_t b)
{
	if (a == 0 || b == 0)
		return 0;
	return alpha_to[modnn((unsigned)index_of[a] + index_of[b])];
}

// The generator polynomial for nroots, coefficients in log form, highest degree first is genpoly[0] (monic)
static void genpoly(unsigned nroots, uint8_t *g)
{
	// g has nroots + 1 coefficients, g[0] the x^nroots one
	uint8_t p[TL_RS_MAX_ROOTS + 1];
	memset(p, 0, sizeof(p));
	p[0] = 1;	// polynomial in normal form, p[i] = coefficient of x^i
	unsigned deg = 0;
	for (unsigned r = 0; r < nroots; r++) {
		uint8_t root = alpha_to[r];	// alpha^(fcr + r), fcr = 0
		// p(x) *= (x + root)
		p[deg + 1] = 0;
		for (int i = (int)deg + 1; i > 0; i--)
			p[i] = p[i - 1] ^ gmul(p[i], root);
		p[0] = gmul(p[0], root);
		deg++;
	}
	for (unsigned i = 0; i <= nroots; i++)
		g[i] = p[nroots - i];	// g[0] = 1 (x^nroots)
}

void tl_rs_encode(const uint8_t *data, size_t k, uint8_t *parity, unsigned nroots)
{
	if (!tables)
		build_tables();
	if (nroots == 0 || nroots > TL_RS_MAX_ROOTS)
		return;
	uint8_t g[TL_RS_MAX_ROOTS + 1];
	genpoly(nroots, g);
	memset(parity, 0, nroots);
	// LFSR division of data(x) * x^nroots by g(x)
	for (size_t i = 0; i < k; i++) {
		uint8_t fb = data[i] ^ parity[0];
		memmove(parity, parity + 1, nroots - 1);
		parity[nroots - 1] = 0;
		if (fb != 0) {
			for (unsigned j = 0; j < nroots; j++)
				parity[j] ^= gmul(fb, g[j + 1]);
		}
	}
}

int tl_rs_decode(uint8_t *cw, size_t n, unsigned nroots, const uint16_t *eras, unsigned neras)
{
	if (!tables)
		build_tables();
	if (nroots == 0 || nroots > TL_RS_MAX_ROOTS || n <= nroots || n > NN)
		return -1;
	if (neras > nroots)
		return -1;

	// Syndromes S_j = r(alpha^j), r_0 the highest degree (n - 1)
	uint8_t s[TL_RS_MAX_ROOTS];
	bool clean = true;
	for (unsigned j = 0; j < nroots; j++) {
		uint8_t acc = 0;
		for (size_t p = 0; p < n; p++)
			acc = gmul(acc, alpha_to[j]) ^ cw[p];	// Horner: r(x) at x = alpha^j
		s[j] = acc;
		if (acc)
			clean = false;
	}
	if (clean)
		return 0;

	// Erasure locator Gamma(x) = prod (1 + X_k x), X_k = alpha^(n-1-pos)
	uint8_t lambda[TL_RS_MAX_ROOTS + 1], b[TL_RS_MAX_ROOTS + 1], t[TL_RS_MAX_ROOTS + 1];
	memset(lambda, 0, sizeof(lambda));
	lambda[0] = 1;
	for (unsigned e = 0; e < neras; e++) {
		if (eras[e] >= n)
			return -1;
		uint8_t X = alpha_to[n - 1 - eras[e]];
		for (int i = (int)e + 1; i > 0; i--)
			lambda[i] ^= gmul(X, lambda[i - 1]);
	}
	memcpy(b, lambda, sizeof(b));
	unsigned el = neras;

	// Berlekamp-Massey from the erasure locator
	for (unsigned r = neras + 1; r <= nroots; r++) {
		uint8_t discr = 0;
		for (unsigned i = 0; i < r; i++) {
			if (i <= nroots && lambda[i] && r - 1 - i < nroots)
				discr ^= gmul(lambda[i], s[r - 1 - i]);
		}
		// b <- x * b (shift) happens in both branches below unless replaced
		if (discr == 0) {
			memmove(b + 1, b, nroots);
			b[0] = 0;
			continue;
		}
		t[0] = lambda[0];
		for (unsigned i = 0; i < nroots; i++)
			t[i + 1] = lambda[i + 1] ^ gmul(discr, b[i]);
		if (2 * el <= r + neras - 1) {
			el = r + neras - el;
			uint8_t inv = alpha_to[modnn(NN - index_of[discr])];
			for (unsigned i = 0; i <= nroots; i++)
				b[i] = gmul(lambda[i], inv);
		} else {
			memmove(b + 1, b, nroots);
			b[0] = 0;
		}
		memcpy(lambda, t, sizeof(lambda));
	}

	unsigned deg = 0;
	for (unsigned i = 0; i <= nroots; i++)
		if (lambda[i])
			deg = i;
	if (deg == 0 || deg > nroots)
		return -1;

	// Chien search over the codeword's positions: Lambda(X^-1) = 0 at an error at degree d (X = alpha^d)
	uint8_t locs[TL_RS_MAX_ROOTS];	// degrees with errors
	unsigned nloc = 0;
	for (unsigned d = 0; d < n; d++) {
		uint8_t xinv = alpha_to[modnn(NN - d)];
		uint8_t acc = 0, pw = 1;
		for (unsigned i = 0; i <= deg; i++) {
			acc ^= gmul(lambda[i], pw);
			pw = gmul(pw, xinv);
		}
		if (acc == 0) {
			if (nloc >= TL_RS_MAX_ROOTS)
				return -1;
			locs[nloc++] = (uint8_t)d;
		}
	}
	if (nloc != deg)
		return -1;

	// Omega(x) = S(x) Lambda(x) mod x^nroots
	uint8_t omega[TL_RS_MAX_ROOTS];
	for (unsigned i = 0; i < nroots; i++) {
		uint8_t acc = 0;
		for (unsigned j = 0; j <= i && j <= deg; j++)
			acc ^= gmul(lambda[j], s[i - j]);
		omega[i] = acc;
	}

	// Forney (fcr = 0): e = X * Omega(X^-1) / Lambda'(X^-1)
	for (unsigned k = 0; k < nloc; k++) {
		unsigned d = locs[k];
		uint8_t X = alpha_to[d];
		uint8_t xinv = alpha_to[modnn(NN - d)];
		uint8_t num = 0, pw = 1;
		for (unsigned i = 0; i < nroots; i++) {
			num ^= gmul(omega[i], pw);
			pw = gmul(pw, xinv);
		}
		// Lambda'(x) = sum over odd i of lambda[i] x^(i-1)
		uint8_t den = 0;
		pw = 1;	// xinv^(i-1) for i = 1, 3, 5...
		uint8_t xinv2 = gmul(xinv, xinv);
		for (unsigned i = 1; i <= deg; i += 2) {
			den ^= gmul(lambda[i], pw);
			pw = gmul(pw, xinv2);
		}
		if (den == 0)
			return -1;
		uint8_t e = gmul(gmul(X, num), alpha_to[modnn(NN - index_of[den])]);
		cw[n - 1 - d] ^= e;
	}

	// Check: the corrected word must have zero syndromes
	for (unsigned j = 0; j < nroots; j++) {
		uint8_t acc = 0;
		for (size_t p = 0; p < n; p++)
			acc = gmul(acc, alpha_to[j]) ^ cw[p];
		if (acc)
			return -1;
	}
	return (int)nloc;
}
