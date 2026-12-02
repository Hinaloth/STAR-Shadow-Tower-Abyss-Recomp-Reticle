// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

struct VS_INPUT
{
	float4 p : POSITION;
	float2 t : TEXCOORD0;
	float4 c : COLOR;
};

struct VS_OUTPUT
{
	float4 p : SV_Position;
	float2 t : TEXCOORD0;
	float4 c : COLOR;
};

cbuffer cb0 : register(b0)
{
	float4 u_source_rect;
	float4 u_target_rect;
	float2 u_source_size;
	float2 u_target_size;
	float2 u_target_resolution;
	float2 u_rcp_target_resolution; // 1 / u_target_resolution
	float2 u_source_resolution;
	float2 u_rcp_source_resolution; // 1 / u_source_resolution
	float u_time;
	float u_crt_lines; // STAR: ps_filter_crt: the game picture's height in lines
	float u_crt_look;  // STAR: ps_filter_crt: which look
};

Texture2D Texture;
SamplerState TextureSampler;

float4 sample_c(float2 uv)
{
	return Texture.Sample(TextureSampler, uv);
}

struct PS_INPUT
{
	float4 p : SV_Position;
	float2 t : TEXCOORD0;
	float4 c : COLOR;
};

struct PS_OUTPUT
{
	float4 c : SV_Target0;
};

VS_OUTPUT vs_main(VS_INPUT input)
{
	VS_OUTPUT output;

	output.p = input.p;
	output.t = input.t;
	output.c = input.c;

	return output;
}

PS_OUTPUT ps_copy(PS_INPUT input)
{
	PS_OUTPUT output;

	output.c = sample_c(input.t);

	return output;
}

float4 ps_crt(PS_INPUT input, int i)
{
	float4 mask[4] =
		{
			float4(1, 0, 0, 0),
			float4(0, 1, 0, 0),
			float4(0, 0, 1, 0),
			float4(1, 1, 1, 0)
		};

	return sample_c(input.t) * saturate(mask[i] + 0.5f);
}

float4 ps_scanlines(PS_INPUT input, int i)
{
	float4 mask[2] =
		{
			float4(1, 1, 1, 0),
			float4(0, 0, 0, 0)
		};

	return sample_c(input.t) * saturate(mask[i] + 0.5f);
}

PS_OUTPUT ps_filter_scanlines(PS_INPUT input)
{
	PS_OUTPUT output;

	uint4 p = (uint4)input.p;

	output.c = ps_scanlines(input, p.y % 2);

	return output;
}

PS_OUTPUT ps_filter_diagonal(PS_INPUT input)
{
	PS_OUTPUT output;

	uint4 p = (uint4)input.p;

	output.c = ps_crt(input, (p.x + (p.y % 3)) % 3);

	return output;
}

PS_OUTPUT ps_filter_triangular(PS_INPUT input)
{
	PS_OUTPUT output;

	uint4 p = (uint4)input.p;

	// output.c = ps_crt(input, ((p.x + (p.y & 1) * 3) >> 1) % 3);
	output.c = ps_crt(input, ((p.x + ((p.y >> 1) & 1) * 3) >> 1) % 3);

	return output;
}

static const float PI = 3.14159265359f;
PS_OUTPUT ps_filter_complex(PS_INPUT input) // triangular
{
	PS_OUTPUT output;

	float2 texdim; 
	Texture.GetDimensions(texdim.x, texdim.y);

	output.c = (0.9 - 0.4 * cos(2 * PI * input.t.y * texdim.y)) * sample_c(float2(input.t.x, (floor(input.t.y * texdim.y) + 0.5) / texdim.y));

	return output;
}

//Lottes CRT
#define MaskingType 4                      //[1|2|3|4] The type of CRT shadow masking used. 1: compressed TV style, 2: Aperture-grille, 3: Stretched VGA style, 4: VGA style.
#define ScanBrightness -8.00               //[-16.0 to 1.0] The overall brightness of the scanline effect. Lower for darker, higher for brighter.
#define FilterCRTAmount -3.00              //[-4.0 to 1.0] The amount of filtering used, to replicate the TV CRT look. Lower for less, higher for more.
#define HorizontalWarp 0.00                //[0.0 to 0.1] The distortion warping effect for the horizontal (x) axis of the screen. Use small increments.
#define VerticalWarp 0.00                  //[0.0 to 0.1] The distortion warping effect for the verticle (y) axis of the screen. Use small increments.
#define MaskAmountDark 0.50                //[0.0 to 1.0] The value of the dark masking line effect used. Lower for darker lower end masking, higher for brighter.
#define MaskAmountLight 1.50               //[0.0 to 2.0] The value of the light masking line effect used. Lower for darker higher end masking, higher for brighter.
#define BloomPixel -1.50                   //[-2.0 -0.5] Pixel bloom radius. Higher for increased softness of bloom.
#define BloomScanLine -2.0                 //[-4.0 -1.0] Scanline bloom radius. Higher for increased softness of bloom.
#define BloomAmount 0.15                   //[0.0 1.0] Bloom intensity. Higher for brighter.
#define Shape 2.0                          //[0.0 10.0] Kernal filter shape. Lower values will darken image and introduce moire patterns if used with curvature.
#define UseShadowMask 1                    //[0 or 1] Enables, or disables the use of the CRT shadow mask. 0 is disabled, 1 is enabled.

float ToLinear1(float c)
{
	return c <= 0.04045 ? c / 12.92 : pow((abs(c) + 0.055) / 1.055, 2.4);
}

float3 ToLinear(float3 c)
{
	return float3(ToLinear1(c.r), ToLinear1(c.g), ToLinear1(c.b));
}

float ToSrgb1(float c)
{
	return c < 0.0031308 ? c * 12.92 : 1.055 * pow(abs(c), 0.41666) - 0.055;
}

float3 ToSrgb(float3 c)
{
	return float3(ToSrgb1(c.r), ToSrgb1(c.g), ToSrgb1(c.b));
}

float3 Fetch(float2 pos, float2 off)
{
	pos = (floor(pos * u_target_size + off) + float2(0.5, 0.5)) / u_target_size;
	if (max(abs(pos.x - 0.5), abs(pos.y - 0.5)) > 0.5)
	{
		return float3(0.0, 0.0, 0.0);
	}
	else
	{
		return ToLinear(Texture.Sample(TextureSampler, pos.xy).rgb);
	}
}

float2 Dist(float2 pos)
{
	pos = pos * float2(640, 480);

	return -((pos - floor(pos)) - float2(0.5, 0.5));
}

float Gaus(float pos, float scale)
{
	return exp2(scale * pos * pos);
}

float3 Horz3(float2 pos, float off)
{
	float3 b = Fetch(pos, float2(-1.0, off));
	float3 c = Fetch(pos, float2(0.0, off));
	float3 d = Fetch(pos, float2(1.0, off));
	float dst = Dist(pos).x;

	// Convert distance to weight.
	float scale = FilterCRTAmount;
	float wb = Gaus(dst - 1.0, scale);
	float wc = Gaus(dst + 0.0, scale);
	float wd = Gaus(dst + 1.0, scale);

	return (b * wb + c * wc + d * wd) / (wb + wc + wd);
}

float3 Horz5(float2 pos, float off)
{
	float3 a = Fetch(pos, float2(-2.0, off));
	float3 b = Fetch(pos, float2(-1.0, off));
	float3 c = Fetch(pos, float2(0.0, off));
	float3 d = Fetch(pos, float2(1.0, off));
	float3 e = Fetch(pos, float2(2.0, off));
	float dst = Dist(pos).x;

	// Convert distance to weight.
	float scale = FilterCRTAmount;

	float wa = Gaus(dst - 2.0, scale);
	float wb = Gaus(dst - 1.0, scale);
	float wc = Gaus(dst + 0.0, scale);
	float wd = Gaus(dst + 1.0, scale);
	float we = Gaus(dst + 2.0, scale);

	return (a * wa + b * wb + c * wc + d * wd + e * we) / (wa + wb + wc + wd + we);
}

float3 Horz7(float2 pos, float off)
{
	float3 a = Fetch(pos, float2(-3.0, off));
	float3 b = Fetch(pos, float2(-2.0, off));
	float3 c = Fetch(pos, float2(-1.0, off));
	float3 d = Fetch(pos, float2( 0.0, off));
	float3 e = Fetch(pos, float2( 1.0, off));
	float3 f = Fetch(pos, float2( 2.0, off));
	float3 g = Fetch(pos, float2( 3.0, off));

	float dst = Dist(pos).x;
	// Convert distance to weight.
	float scale = BloomPixel;
	float wa = Gaus(dst - 3.0, scale);
	float wb = Gaus(dst - 2.0, scale);
	float wc = Gaus(dst - 1.0, scale);
	float wd = Gaus(dst + 0.0, scale);
	float we = Gaus(dst + 1.0, scale);
	float wf = Gaus(dst + 2.0, scale);
	float wg = Gaus(dst + 3.0, scale);

	// Return filtered sample.
	return (a * wa + b * wb + c * wc + d * wd + e * we + f * wf + g * wg) / (wa + wb + wc + wd + we + wf + wg);
}

// Return scanline weight.
float Scan(float2 pos, float off)
{
	float dst = Dist(pos).y;
	return Gaus(dst + off, ScanBrightness);
}

float BloomScan(float2 pos, float off)
{
	float dst = Dist(pos).y;

	return Gaus(dst + off, BloomScanLine);
}

float3 Tri(float2 pos)
{
	float3 a = Horz3(pos, -1.0);
	float3 b = Horz5(pos, 0.0);
	float3 c = Horz3(pos, 1.0);

	float wa = Scan(pos, -1.0);
	float wb = Scan(pos, 0.0);
	float wc = Scan(pos, 1.0);

	return (a * wa) + (b * wb) + (c * wc);
}

float3 Bloom(float2 pos)
{
	float3 a = Horz5(pos,-2.0);
	float3 b = Horz7(pos,-1.0);
	float3 c = Horz7(pos, 0.0);
	float3 d = Horz7(pos, 1.0);
	float3 e = Horz5(pos, 2.0);

	float wa = BloomScan(pos,-2.0);
	float wb = BloomScan(pos,-1.0); 
	float wc = BloomScan(pos, 0.0);
	float wd = BloomScan(pos, 1.0);
	float we = BloomScan(pos, 2.0);

	return a * wa + b * wb + c * wc + d * wd + e * we;
}

float2 Warp(float2 pos)
{
	pos = pos * 2.0 - 1.0;
	pos *= float2(1.0 + (pos.y * pos.y) * HorizontalWarp, 1.0 + (pos.x * pos.x) * VerticalWarp);
	return pos * 0.5 + 0.5;
}

float3 Mask(float2 pos)
{
#if MaskingType == 1
	// Very compressed TV style shadow mask.
	float lines = MaskAmountLight;
	float odd = 0.0;

	if (frac(pos.x / 6.0) < 0.5)
	{
		odd = 1.0;
	}
	if (frac((pos.y + odd) / 2.0) < 0.5)
	{
		lines = MaskAmountDark;
	}
	pos.x = frac(pos.x / 3.0);
	float3 mask = float3(MaskAmountDark, MaskAmountDark, MaskAmountDark);

	if (pos.x < 0.333)
	{
		mask.r = MaskAmountLight;
	}
	else if (pos.x < 0.666)
	{
		mask.g = MaskAmountLight;
	}
	else
	{
		mask.b = MaskAmountLight;
	}

	mask *= lines;

	return mask;

#elif MaskingType == 2
	// Aperture-grille.
	pos.x = frac(pos.x / 3.0);
	float3 mask = float3(MaskAmountDark, MaskAmountDark, MaskAmountDark);

	if (pos.x < 0.333)
	{
		mask.r = MaskAmountLight;
	}
	else if (pos.x < 0.666)
	{
		mask.g = MaskAmountLight;
	}
	else
	{
		mask.b = MaskAmountLight;
	}

	return mask;

#elif MaskingType == 3
	// Stretched VGA style shadow mask (same as prior shaders).
	pos.x += pos.y * 3.0;
	float3 mask = float3(MaskAmountDark, MaskAmountDark, MaskAmountDark);
	pos.x = frac(pos.x / 6.0);

	if (pos.x < 0.333)
	{
		mask.r = MaskAmountLight;
	}
	else if (pos.x < 0.666)
	{
		mask.g = MaskAmountLight;
	}
	else
	{
		mask.b = MaskAmountLight;
	}

	return mask;

#else
	// VGA style shadow mask.
	pos.xy = floor(pos.xy * float2(1.0, 0.5));
	pos.x += pos.y * 3.0;

	float3 mask = float3(MaskAmountDark, MaskAmountDark, MaskAmountDark);
	pos.x = frac(pos.x / 6.0);

	if (pos.x < 0.333)
	{
		mask.r = MaskAmountLight;
	}
	else if (pos.x < 0.666)
	{
		mask.g = MaskAmountLight;
	}
	else
	{
		mask.b = MaskAmountLight;
	}
	return mask;
#endif
}

float4 LottesCRTPass(float4 fragcoord)
{
	float4 color;
	fragcoord -= u_target_rect;
	float2 inSize = u_target_resolution - (2 * u_target_rect.xy);

	float2 pos = Warp(fragcoord.xy / inSize);
	color.rgb = Tri(pos);
	color.rgb += Bloom(pos) * BloomAmount;
#if UseShadowMask
	color.rgb *= Mask(fragcoord.xy);
#endif
	color.rgb = ToSrgb(color.rgb);
	color.a = 1.0;

	return color;
}

PS_OUTPUT ps_filter_lottes(PS_INPUT input)
{
	PS_OUTPUT output;
	output.c = LottesCRTPass(input.p);

	return output;
}

// STAR 2026-12-02: ps_filter_crt, as in shaders/vulkan/present.glsl (written there, translated here):
// STAR 2026-12-02: CRT looks that follow the game's own lines (u_crt_lines: the PS2 picture's height, 448, or half
// of it for bold lines, the option crt_lines), not the rows of the screen (ps_filter_scanlines darkens every other row
// of the screen). In linear light. Each screen pixel takes the beam's light over its own height (three samples), so a
// screen with few pixels per line shows the lines fainter rather than in bands. The light the mask and the gaps
// between the lines take is given back (the game is a dark one); bright parts roll off instead of clipping.
// The looks (u_crt_look; crt_look below holds their values):
//   1 TV: a home set: soft, slot mask, glow, curved.   2 Monitor: sharper lines, stripes, flat.   3 Scanlines only.
//   4 Sony KV-27FS120 (FD Trinitron WEGA, 27"): flat glass, aperture grille (pitch not published: about 0.75 mm),
//     crisp edges (its velocity modulation, which cannot be turned off), the cool white of a home set.
//   5 JVC D-Series (AV-27D302/305, 27"): curved glass, slot mask 0.87 mm, very sharp with a little ringing (its
//     sharpness), the cool white of its Standard mode, strong reds (crtdatabase.com).
//   6 Sony PVM-14M2U (13" viewable): aperture grille 0.25 mm, 600 TVL, a Trinitron's glass (curved across only),
//     a narrow beam, D65.
//   7 Ikegami TM14-20R (13" viewable): dot shadow mask 0.31 mm with a black matrix, 700 TVL, curved glass, aperture
//     correction (crisp edges), SMPTE-C phosphors ("ASP standard", Ikegami's brochure), D65.
// A mask is drawn at the screen's pixels from the set's pitch: one the screen cannot show (a 0.25 mm grille on 1080p)
// is drawn in the finest pattern it can, and fainter, as such a mask looks from a sitting distance.

float3 crt_fetch(float2 uv)
{
	float2 lo = u_source_rect.xy + 0.5 * u_rcp_source_resolution;
	float2 hi = u_source_rect.zw - 0.5 * u_rcp_source_resolution;
	return pow(abs(Texture.SampleLevel(TextureSampler, clamp(uv, lo, hi), 0).rgb), float3(2.2, 2.2, 2.2));
}

// game line n (0: the top one) at x: the source's rows for it, averaged; side: the neighbours' weight at +-dx across
// (above 0 softer, below 0 crisper edges with a little ringing)
float3 crt_line(float x, float n, float h, float dx, float side)
{
	float y = u_source_rect.y + (n + 0.5) * h;
	float3 c = (crt_fetch(float2(x, y - 0.3 * h)) + crt_fetch(float2(x, y)) + crt_fetch(float2(x, y + 0.3 * h))) / 3.0;
	if (side != 0.0)
		c = max((1.0 - 2.0 * side) * c + side * (crt_fetch(float2(x - dx, y)) + crt_fetch(float2(x + dx, y))), float3(0.0, 0.0, 0.0));
	return c;
}

// the light of a line at distance d (in lines) from its centre: brighter lines are wider, as a CRT's beam
float3 crt_beam(float d, float3 c, float sharp)
{
	float3 wid = 2.0 + 2.0 * pow(abs(c), float3(4.0, 4.0, 4.0));
	float3 w = (abs(d) / sharp) * rsqrt(0.5 * wid);
	return 1.4 * exp(-pow(w, wid)) / (0.6 + 0.2 * wid);
}

// the phosphors at screen pixel px, n pixels a triad (2: magenta and green, 3: red, green, blue, 4: those and a gap,
// 6: each colour two pixels wide); kind 2 adds a slot mask's bridges, offset between neighbouring triads; kind 3: dots,
// every other row of them offset by half a triad, with dark gaps between the rows. Its average is 1.
float3 crt_mask(float2 px, int kind, float n, float dark)
{
	float x = floor(px.x);
	float y = floor(px.y);
	float rowh = max(2.0, floor(n * 0.9 + 0.5));
	if (kind == 3 && fmod(floor(y / rowh), 2.0) > 0.5)
		x += floor(n / 2.0);
	float i = fmod(x, n);
	float3 m;
	float average;
	if (n < 2.5)
	{
		m = i < 0.5 ? float3(1.0, dark, 1.0) : float3(dark, 1.0, dark);
		average = 0.5 + 0.5 * dark;
	}
	else if (n < 3.5)
	{
		m = i < 0.5 ? float3(1.0, dark, dark) : (i < 1.5 ? float3(dark, 1.0, dark) : float3(dark, dark, 1.0));
		average = (1.0 + 2.0 * dark) / 3.0;
	}
	else if (n < 4.5)
	{
		m = i < 0.5 ? float3(1.0, dark, dark) : (i < 1.5 ? float3(dark, 1.0, dark) : (i < 2.5 ? float3(dark, dark, 1.0) : float3(dark, dark, dark)));
		average = (1.0 + 3.0 * dark) / 4.0;
	}
	else
	{
		m = i < 1.5 ? float3(1.0, dark, dark) : (i < 3.5 ? float3(dark, 1.0, dark) : float3(dark, dark, 1.0));
		average = (1.0 + 2.0 * dark) / 3.0;
	}
	if (kind == 2)
	{
		float p = n < 3.5 ? 4.0 : 2.0 * n;
		if (fmod(y + 0.5 * p * fmod(floor(x / n), 2.0), p) < 0.5)
			m *= dark;
		average *= (p - 1.0 + dark) / p;
	}
	else if (kind == 3)
	{
		if (fmod(y, rowh) > rowh - 1.5)
			m *= 0.5 + 0.5 * dark;
		average *= (rowh - 0.5 + 0.5 * dark) / rowh;
	}
	return m / average;
}

// the light around a point (glow): eight samples on two rings, r and 2r
float3 crt_glow(float2 uv, float2 r)
{
	float3 g = crt_fetch(uv + float2(r.x, 0.0)) + crt_fetch(uv - float2(r.x, 0.0)) + crt_fetch(uv + float2(0.0, r.y)) + crt_fetch(uv - float2(0.0, r.y));
	float2 q = 1.41 * r;
	g += crt_fetch(uv + q) + crt_fetch(uv - q) + crt_fetch(uv + float2(q.x, -q.y)) + crt_fetch(uv + float2(-q.x, q.y));
	return g / 8.0;
}

// bright parts roll off from 0.8 instead of clipping
float3 crt_shoulder(float3 c)
{
	return lerp(c, 0.8 + 0.2 * (1.0 - exp(-(c - 0.8) / 0.2)), step(0.8, c));
}

struct CrtLook
{
	float2 warp;    // the glass's curve: across, down (0: flat)
	float corner; // the rounded corners' radius, of the picture's height
	float sharp;  // the beam's width (lower: narrower, deeper gaps between the lines)
	float hoff;   // across: the neighbours' distance in game pixels ...
	float hside;  // ... and their weight (crt_line)
	float glow;   // light spread around bright parts
	int mask;     // 0 none, 1 stripes (aperture grille), 2 slots, 3 dots
	float triads; // the mask's triads across a 4:3 picture
	float dark;   // the mask's dark phosphors (1: no mask)
	float3 white;   // the white point, as gains (1, 1, 1: D65)
	float red;    // reds pushed
	int gamut;    // 0 the screen's own colours, 1 SMPTE-C phosphors
};

CrtLook crt_look(int look)
{
	CrtLook L;
	L.warp = float2(0.0, 0.0);
	L.corner = 0.0;
	L.sharp = 0.30;
	L.hoff = 1.0;
	L.hside = 0.0;
	L.glow = 0.0;
	L.mask = 0;
	L.triads = 480.0;
	L.dark = 1.0;
	L.white = float3(1.0, 1.0, 1.0);
	L.red = 0.0;
	L.gamut = 0;
	if (look == 1) // TV
	{
		L.warp = float2(0.03, 0.04); L.corner = 0.03; L.sharp = 0.34; L.hoff = 0.35; L.hside = 0.25; L.glow = 0.12;
		L.mask = 2; L.dark = 0.65;
	}
	else if (look == 2) // monitor
	{
		L.sharp = 0.26; L.glow = 0.05; L.mask = 1; L.dark = 0.55;
	}
	else if (look == 4) // Sony KV-27FS120
	{
		L.corner = 0.015; L.sharp = 0.32; L.hside = -0.05; L.glow = 0.10; L.mask = 1; L.triads = 730.0; L.dark = 0.60;
		L.white = float3(0.95, 1.0, 1.12);
	}
	else if (look == 5) // JVC D-Series
	{
		L.warp = float2(0.03, 0.04); L.corner = 0.03; L.sharp = 0.34; L.hside = -0.10; L.glow = 0.12; L.mask = 2;
		L.triads = 630.0; L.dark = 0.62; L.white = float3(0.95, 1.0, 1.12); L.red = 0.10;
	}
	else if (look == 6) // Sony PVM-14M2U
	{
		L.warp = float2(0.0, 0.035); L.corner = 0.02; L.sharp = 0.25; L.hoff = 0.5; L.hside = 0.05; L.glow = 0.04;
		L.mask = 1; L.triads = 1057.0; L.dark = 0.55;
	}
	else if (look == 7) // Ikegami TM14-20R
	{
		L.warp = float2(0.03, 0.04); L.corner = 0.02; L.sharp = 0.28; L.hside = -0.04; L.glow = 0.05; L.mask = 3;
		L.triads = 980.0; L.dark = 0.5; L.gamut = 1;
	}
	return L;
}

float4 crt_pass(float2 frag)
{
	CrtLook L = crt_look(int(u_crt_look + 0.5));
	float lines = u_crt_lines > 100.0 ? u_crt_lines : 448.0;
	// the glass's curve: the picture bows out a little, the corners of the screen stay dark
	float2 p = (frag - u_target_rect.xy) / u_target_size; // 0 to 1 across the picture
	float2 c = p * 2.0 - 1.0;
	c *= float2(1.0 + c.y * c.y * L.warp.x, 1.0 + c.x * c.x * L.warp.y);
	p = c * 0.5 + 0.5;
	float2 d = (0.5 - abs(p - 0.5)) * u_target_size; // pixels to the nearest edges
	float edge = min(d.x, d.y);
	float r = L.corner * u_target_size.y;
	if (r > 0.0)
	{
		float2 k = max(float2(r, r) - d, float2(0.0, 0.0));
		edge = min(edge, r - length(k));
	}
	edge = clamp(edge + 0.5, 0.0, 1.0);
	float2 size = u_source_rect.zw - u_source_rect.xy;
	float h = size.y / lines;     // a line's height in the source
	float x = u_source_rect.x + p.x * size.x;
	float yl = p.y * lines - 0.5; // in lines: line n's centre at n
	float n0 = floor(yl);
	float dx = L.hoff * size.x / 640.0; // (the game's pictures are 640 pixels across)
	float3 c0 = crt_line(x, n0 - 1.0, h, dx, L.hside);
	float3 c1 = crt_line(x, n0, h, dx, L.hside);
	float3 c2 = crt_line(x, n0 + 1.0, h, dx, L.hside);
	float3 c3 = crt_line(x, n0 + 2.0, h, dx, L.hside);
	float foot = lines / u_target_size.y; // a screen pixel's height in lines
	float3 col = float3(0.0, 0.0, 0.0);
	for (int i = -1; i <= 1; i++)
	{
		float y = yl + float(i) * foot / 3.0;
		col += c0 * crt_beam(y - n0 + 1.0, c0, L.sharp) + c1 * crt_beam(y - n0, c1, L.sharp) +
		       c2 * crt_beam(y - n0 - 1.0, c2, L.sharp) + c3 * crt_beam(y - n0 - 2.0, c3, L.sharp);
	}
	col /= 3.0 * 2.5 * L.sharp; // (a flat field keeps its brightness)
	if (L.glow > 0.0)
	{
		float2 gr = 1.5 * (u_target_size.y / lines) * size / u_target_size; // a line and a half on the screen
		col = (col + L.glow * crt_glow(float2(x, u_source_rect.y + p.y * size.y), gr)) / (1.0 + L.glow);
	}
	if (L.gamut == 1) // SMPTE-C phosphors, shown on an sRGB screen
		col = float3(dot(float3(0.9394, 0.0503, 0.0100), col), dot(float3(0.0179, 0.9658, 0.0166), col), dot(float3(-0.0016, -0.0044, 1.0058), col));
	col *= L.white;
	if (L.red > 0.0)
		col.r += L.red * max(col.r - 0.5 * (col.g + col.b), 0.0);
	if (L.mask > 0)
	{
		float ppt = u_target_size.y * (4.0 / 3.0) / L.triads; // screen pixels a triad
		float n = ppt < 2.5 ? 2.0 : (ppt < 3.5 ? 3.0 : (ppt < 5.0 ? 4.0 : 6.0));
		col *= crt_mask(frag, L.mask, n, lerp(1.0, L.dark, clamp(ppt / n, 0.3, 1.0)));
	}
	return float4(pow(crt_shoulder(max(col, float3(0.0, 0.0, 0.0))), float3(1.0 / 2.2, 1.0 / 2.2, 1.0 / 2.2)) * edge, 1.0);
}

PS_OUTPUT ps_filter_crt(PS_INPUT input)
{
	PS_OUTPUT output;
	output.c = crt_pass(input.p.xy);
	return output;
}

PS_OUTPUT ps_4x_rgss(PS_INPUT input)
{
	PS_OUTPUT output;

	float2 dxy = float2(ddx(input.t.x), ddy(input.t.y));
	float3 color = 0;

	float s = 1.0/8.0;
	float l = 3.0/8.0;

	color += sample_c(input.t + float2( s, l) * dxy).rgb;
	color += sample_c(input.t + float2( l,-s) * dxy).rgb;
	color += sample_c(input.t + float2(-s,-l) * dxy).rgb;
	color += sample_c(input.t + float2(-l, s) * dxy).rgb;

	output.c = float4(color * 0.25,1);
	return output;
}

PS_OUTPUT ps_automagical_supersampling(PS_INPUT input)
{
	PS_OUTPUT output;

	float2 ratio = (u_source_size / u_target_size) * 0.5;
	float2 steps = floor(ratio);
	float3 col = sample_c(input.t).rgb;
	float div = 1;

	for (float y = 0; y < steps.y; y++)
	{
		for (float x = 0; x < steps.x; x++)
		{
			float2 offset = float2(x,y) - ratio * 0.5;
			col += sample_c(input.t + offset * u_rcp_source_resolution * 2.0).rgb;
			div++;
		}
	}

	output.c = float4(col / div, 1);
	return output;
}
