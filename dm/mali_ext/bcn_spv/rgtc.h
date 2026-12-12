/* Copyright (c) 2020-2023 Hans-Kristian Arntzen
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef RGTC_H_
#define RGTC_H_

float decode_alpha_rgtc(uvec2 payload, int linear_pixel)
{
	float ep0 = float(int(payload.x & 0xffu)) / 255.0;
	float ep1 = float(((payload.x >> 8) & 0xffu)) / 255.0;
	bool range7 = ep0 > ep1;

	int bit_offset = 16 + linear_pixel * 3;
	uint bits;
	if (bit_offset <= 29)
		bits = bitfieldExtract(payload.x, bit_offset, 3);
	else if (bit_offset >= 32)
		bits = bitfieldExtract(payload.y, bit_offset - 32, 3);
	else
		bits = bitfieldExtract(payload.x, 31, 1) | ((payload.y & 3) << 1);

	float res;

	if (bits < 2)
		res = bits != 0 ? ep1 : ep0;
	else if (range7)
		res = mix(ep0, ep1, (1.0 / 7.0) * float(bits - 1));
	else if (bits > 5)
		res = float(bits & 1);
	else
		res = mix(ep0, ep1, (1.0 / 5.0) * float(bits - 1));

	return res;
}

// MaliPeanutGPT M9B-1: Khronos RGTC SNORM decoding (-128 clamped to -127 / -1.0; 6-value mode maps 6 -> -1.0, 7 -> +1.0)
float decode_alpha_rgtc_snorm(uvec2 payload, int linear_pixel)
{
	int e0 = bitfieldExtract(int(payload.x), 0, 8);
	int e1 = bitfieldExtract(int(payload.x), 8, 8);
	float ep0 = max(float(e0) / 127.0, -1.0);
	float ep1 = max(float(e1) / 127.0, -1.0);
	bool range7 = e0 > e1;

	int bit_offset = 16 + linear_pixel * 3;
	uint bits;
	if (bit_offset <= 29)
		bits = bitfieldExtract(payload.x, bit_offset, 3);
	else if (bit_offset >= 32)
		bits = bitfieldExtract(payload.y, bit_offset - 32, 3);
	else
		bits = bitfieldExtract(payload.x, 31, 1) | ((payload.y & 3u) << 1);

	float res;
	if (bits < 2u)
		res = bits != 0u ? ep1 : ep0;
	else if (range7)
		res = mix(ep0, ep1, (1.0 / 7.0) * float(bits - 1u));
	else if (bits > 5u)
		res = (bits == 6u) ? -1.0 : 1.0;
	else
		res = mix(ep0, ep1, (1.0 / 5.0) * float(bits - 1u));

	return res;
}

#endif