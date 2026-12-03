// dear imgui: Graphics API Abstraction - HDR output shared by the backends
// The settings (ImPlatform_SetHdr), what they resolve to on the window's display, the final pass's constants and its
// HLSL. The final pass maps the content plane (linear Rec.709, half float) to the display, composites the UI plane
// (8-bit, sRGB encoded and premultiplied as Dear ImGui blends it) over it in the UI's encoding, so the UI keeps the
// pixels it has in SDR, and encodes the result for the swap chain.
// JP2499 is Juan Pablo Zambrano's picture formation (jedypod/JP2499, Jp-DRT.dctl), with its default controls.

#include "ImPlatform_Internal.h"

#if IMPLATFORM_GFX_SUPPORT_HDR

#include <math.h>

static ImPlatform_HdrDesc g_HdrDesc = { ImPlatform_HdrOutput_Off, ImPlatform_DisplayMapper_JP2499, 0.0f, 0.0f, 0.0f };

extern "C" {

bool g_ImPlatform_HdrChanged = false;

IMPLATFORM_API ImPlatform_HdrDesc ImPlatform_HdrDesc_Default(void)
{
    ImPlatform_HdrDesc desc = { ImPlatform_HdrOutput_Auto, ImPlatform_DisplayMapper_JP2499, 0.0f, 0.0f, 0.0f };
    return desc;
}

IMPLATFORM_API void ImPlatform_SetHdr(const ImPlatform_HdrDesc* desc)
{
    if (!desc)
        return;
    g_HdrDesc = *desc;
    g_ImPlatform_HdrChanged = true;
}

ImPlatform_HdrOutput ImPlatform_Hdr_Resolve(float* paper_white, float* peak)
{
    ImPlatform_DisplayInfo info = {};
#if IMPLATFORM_APP_SUPPORT_WINDOW_STATE
    const bool known = ImPlatform_GetDisplayInfo(&info);
#else
    const bool known = false;
#endif
    ImPlatform_HdrOutput output = g_HdrDesc.output;
    if (output == ImPlatform_HdrOutput_Auto)
        output = known && !info.hdr ? ImPlatform_HdrOutput_SDR : ImPlatform_HdrOutput_HDR10;
    float white = g_HdrDesc.paper_white > 0.0f ? g_HdrDesc.paper_white
                : info.hdr && info.sdr_white_level > 0.0f ? info.sdr_white_level : 200.0f;
    float top = g_HdrDesc.peak > 0.0f ? g_HdrDesc.peak : info.max_luminance > 0.0f ? info.max_luminance : 1000.0f;
    if (output == ImPlatform_HdrOutput_SDR || top < white)
        top = white;    // SDR shows nothing above its white
    *paper_white = white;
    *peak = top;
    return output;
}

// JP2499's hue geometry, in double precision once per setting
typedef struct { double m[9]; } ImPlatform_Mat3;
typedef struct { double prim[6]; } ImPlatform_Chroma;     // xy of the 3 primaries; white is (1/3, 1/3)

static ImPlatform_Mat3 ImPlatform_Mat3_Invert(const ImPlatform_Mat3& a)
{
    const double A = a.m[4] * a.m[8] - a.m[5] * a.m[7], B = -(a.m[3] * a.m[8] - a.m[5] * a.m[6]), C = a.m[3] * a.m[7] - a.m[4] * a.m[6];
    const double det = a.m[0] * A + a.m[1] * B + a.m[2] * C;
    const double id = det != 0.0 ? 1.0 / det : 0.0;
    ImPlatform_Mat3 o = { { A * id, (a.m[2] * a.m[7] - a.m[1] * a.m[8]) * id, (a.m[1] * a.m[5] - a.m[2] * a.m[4]) * id,
                            B * id, (a.m[0] * a.m[8] - a.m[2] * a.m[6]) * id, (a.m[2] * a.m[3] - a.m[0] * a.m[5]) * id,
                            C * id, (a.m[1] * a.m[6] - a.m[0] * a.m[7]) * id, (a.m[0] * a.m[4] - a.m[1] * a.m[3]) * id } };
    return o;
}

static ImPlatform_Mat3 ImPlatform_Mat3_Mul(const ImPlatform_Mat3& a, const ImPlatform_Mat3& b)
{
    ImPlatform_Mat3 o;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            o.m[r * 3 + c] = a.m[r * 3 + 0] * b.m[c] + a.m[r * 3 + 1] * b.m[3 + c] + a.m[r * 3 + 2] * b.m[6 + c];
    return o;
}

// Primaries rotated and scaled around white, on a hexagonal boundary
static ImPlatform_Chroma ImPlatform_Jp2499_Chroma(const double rot[3], const double scale[3])
{
    const double pi = 3.14159265358979323846;
    ImPlatform_Chroma out;
    for (int i = 0; i < 3; i++)
    {
        const double a = rot[i] + i * 2.0 * pi / 3.0;
        const double asin_c = pi / 2.0 - acos(cos(3.0 * a));
        const double triangle = cos(pi / 3.0) / cos((2.0 * asin_c + pi) / 6.0) * 0.3;
        out.prim[i * 2 + 0] = cos(a) * triangle * (1.0 - scale[i]) + 1.0 / 3.0;
        out.prim[i * 2 + 1] = sin(a) * triangle * (1.0 - scale[i]) + 1.0 / 3.0;
    }
    return out;
}

// RGB to XYZ from the primaries, white (1/3, 1/3)
static ImPlatform_Mat3 ImPlatform_Jp2499_Npm(const ImPlatform_Chroma& c)
{
    ImPlatform_Mat3 M;
    for (int i = 0; i < 3; i++)
    {
        const double x = c.prim[i * 2], y = c.prim[i * 2 + 1];
        M.m[i] = x / y;
        M.m[3 + i] = 1.0;
        M.m[6 + i] = (1.0 - x - y) / y;
    }
    const ImPlatform_Mat3 inv = ImPlatform_Mat3_Invert(M);
    double S[3];
    for (int r = 0; r < 3; r++)
        S[r] = inv.m[r * 3] + inv.m[r * 3 + 1] + inv.m[r * 3 + 2];     // White's XYZ is (1, 1, 1)
    for (int r = 0; r < 3; r++)
        for (int i = 0; i < 3; i++)
            M.m[r * 3 + i] *= S[i];
    return M;
}

static ImPlatform_Mat3 ImPlatform_Jp2499_ToUnity(const ImPlatform_Chroma& c)
{
    const double zero[3] = { 0.0, 0.0, 0.0 };
    return ImPlatform_Mat3_Mul(ImPlatform_Mat3_Invert(ImPlatform_Jp2499_Npm(ImPlatform_Jp2499_Chroma(zero, zero))), ImPlatform_Jp2499_Npm(c));
}

static void ImPlatform_Hdr_Rows(const ImPlatform_Mat3& m, float* out)
{
    for (int r = 0; r < 3; r++)
    {
        for (int c = 0; c < 3; c++)
            out[r * 4 + c] = (float)m.m[r * 3 + c];
        out[r * 4 + 3] = 0.0f;
    }
}

// SMPTE ST 2084 inverse EOTF: nits to the PQ signal
static double ImPlatform_Hdr_Pq(double nits)
{
    const double y = pow(nits / 10000.0, 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), 78.84375);
}

void ImPlatform_Hdr_Constants(ImPlatform_HdrOutput output, float paper_white, float peak, ImPlatform_HdrConstants* out)
{
    // The default controls of Jp-DRT.dctl
    const double hue_flight[3] = { 0.08, -0.05, -0.142 };
    const double chroma_attenuation[3] = { 0.15, 0.20, 0.128 };
    const double purity[3] = { 0.15, 0.20, 0.0 };
    ImPlatform_Hdr_Rows(ImPlatform_Jp2499_ToUnity(ImPlatform_Jp2499_Chroma(hue_flight, chroma_attenuation)), out->inset);
    ImPlatform_Hdr_Rows(ImPlatform_Mat3_Invert(ImPlatform_Jp2499_ToUnity(ImPlatform_Jp2499_Chroma(hue_flight, purity))), out->outset_inv);

    // Michaelis-Menten tonescale. Its output is 1.0 at 100 nits for a peak Lp: Lp is the peak in units of paper white
    // times 100, so 1.0 out is paper white and the peak lands on the display's
    const double Lp = 100.0 * (double)peak / (double)paper_white;
    const double C = 1.15, FL = 0.041, gb = 0.12;
    const double px = 256.0 * log2(Lp) / log2(100.0) - 128.0;
    const double py = Lp / 100.0;
    const double gx = 0.18;
    const double gy = 0.1 * (1.0 + gb * log2(py));
    const double s0 = (gy + sqrt(gy * (4.0 * FL + gy))) / 2.0;
    const double m0 = (py + sqrt(py * (4.0 * FL + py))) / 2.0;
    const double ip = 1.0 / C;
    const double S = (px * gx * (pow(m0, ip) - pow(s0, ip))) / (px * pow(s0, ip) - gx * pow(m0, ip));
    const double M = pow(m0, ip) * (S + px) / px;
    out->tonescale[0] = (float)M;
    out->tonescale[1] = (float)S;
    out->tonescale[2] = (float)C;
    out->tonescale[3] = (float)FL;
    out->params[0] = paper_white;
    out->params[1] = peak;
    out->params[2] = (float)output;
    out->params[3] = (float)g_HdrDesc.display_mapper;
    const float content_peak = g_HdrDesc.content_peak > 0.0f ? g_HdrDesc.content_peak : 10000.0f;
    out->mapping[0] = content_peak;
    out->mapping[1] = (float)ImPlatform_Hdr_Pq(content_peak);
    out->mapping[2] = (float)ImPlatform_Hdr_Pq(peak);
    out->mapping[3] = 0.0f;
}

const char* ImPlatform_Hdr_HLSL(void)
{
    return R"(
Texture2D content_plane : register(t0);
Texture2D ui_plane : register(t1);
cbuffer HdrConstants : register(b0)
{
    float4 inset[3];
    float4 outset_inv[3];
    float4 tonescale;   // m, s, c, flare
    float4 params;      // paper white, peak, output (2 SDR, 3 HDR10, 4 scRGB), ImPlatform_DisplayMapper
    float4 clear_color;
    float4 mapping;     // content peak (nits), PQ of the content peak, PQ of the peak
};

float4 vs_main(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
}

// Michaelis-Menten tonescale (m x / (x + s))^c, then the flare toe x^2 / (x + fl)
float tonescale_flare(float x)
{
    if (x <= 0.0)
        return x;
    float t = pow(abs(tonescale.x * x / (x + tonescale.y)), tonescale.z);
    return t * t / (t + tonescale.w);
}

float sdiv(float a, float b) { return b == 0.0 ? 0.0 : a / b; }

// Power toe on a channel ratio (p 0.05, threshold 1): unchanged above 1, compressed below
float powerptoe(float x)
{
    if (x > 1.0)
        return x;
    return (x - 1.0) * pow(pow(abs(1.0 - x), 20.0) + 1.0, -0.05) + 1.0;
}

float3 ratio_toe(float3 c)
{
    float lum = dot(max(c, 0.0), float3(0.25, 0.45, 0.3));
    return float3(powerptoe(sdiv(c.r, lum)), powerptoe(sdiv(c.g, lum)), powerptoe(sdiv(c.b, lum))) * lum;
}

// Scene-linear Rec.709 to display-linear Rec.709, 1.0 = paper white
float3 jp2499(float3 c)
{
    c = clamp(c, -65504.0, 65504.0);
    float mx = max(c.r, max(c.g, c.b));
    c = ratio_toe(c);
    c = float3(dot(inset[0].xyz, c), dot(inset[1].xyz, c), dot(inset[2].xyz, c));
    c = float3(tonescale_flare(c.r), tonescale_flare(c.g), tonescale_flare(c.b));
    float ts = tonescale_flare(mx);
    c = float3(dot(outset_inv[0].xyz, c), dot(outset_inv[1].xyz, c), dot(outset_inv[2].xyz, c));
    float omx = max(c.r, max(c.g, c.b));
    c = ratio_toe(c);
    return float3(sdiv(c.r * ts, omx), sdiv(c.g * ts, omx), sdiv(c.b * ts, omx));
}

// The sRGB curve, continued above 1 for content brighter than paper white
float3 srgb_encode(float3 x) { return x <= 0.0031308 ? x * 12.92 : 1.055 * pow(abs(x), 1.0 / 2.4) - 0.055; }
float3 srgb_decode(float3 x) { return x <= 0.04045 ? x / 12.92 : pow(abs((x + 0.055) / 1.055), 2.4); }

float3 pq_encode(float3 nits)
{
    float3 y = pow(saturate(nits / 10000.0), 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), 78.84375);
}

float pq_decode(float e)
{
    float p = pow(saturate(e), 1.0 / 78.84375);
    return pow(max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), 1.0 / 0.1593017578125) * 10000.0;
}

// BT.2390 EETF (BT.2408 Annex 5), black levels 0: the largest channel's PQ value rolled off from the content peak to
// the display's above the knee, the color scaled with it. Display-linear in and out, 1.0 = paper white
float3 bt2390(float3 c)
{
    float m = max(c.r, max(c.g, c.b));
    if (m <= 0.0)
        return float3(0.0, 0.0, 0.0);
    float e1 = saturate(pq_encode(m * params.x).x / mapping.y);
    float max_lum = mapping.z / mapping.y;
    float ks = 1.5 * max_lum - 0.5;
    float e2 = e1;
    if (ks < 1.0 && e1 >= ks)
    {
        float t = (e1 - ks) / (1.0 - ks);
        float t2 = t * t, t3 = t2 * t;
        e2 = (2.0 * t3 - 3.0 * t2 + 1.0) * ks + (t3 - 2.0 * t2 + t) * (1.0 - ks) + (-2.0 * t3 + 3.0 * t2) * max_lum;
    }
    return c * (pq_decode(e2 * mapping.y) / params.x / m);
}

// Extended Reinhard on Rec.709 luminance, in units of the display's peak: the content peak lands on the peak
float3 reinhard(float3 c)
{
    float l = dot(c, float3(0.2126, 0.7152, 0.0722));
    if (l <= 0.0)
        return float3(0.0, 0.0, 0.0);
    float top = params.y / params.x;
    float white = max(mapping.x / params.y, 1.0);
    float x = l / top;
    float y = x * (1.0 + x / (white * white)) / (1.0 + x);
    return c * (y * top / l);
}

static const float3x3 rec709_to_rec2020 =
{
    0.6274040, 0.3292820, 0.0433136,
    0.0690970, 0.9195400, 0.0113612,
    0.0163916, 0.0880132, 0.8955950
};

// Uchimura 2017 (Gran Turismo), default shape: contrast 1, linear from 0.22 over 0.4 of the range, toe 1.33, no
// pedestal; p is the maximum, in paper whites
float3 gran_turismo(float3 x, float p)
{
    const float a = 1.0, m = 0.22, l = 0.4, c = 1.33;
    float l0 = (p - m) * l / a;
    float s0 = m + l0;
    float s1 = m + a * l0;
    float cp = -(a * p) / (p - s1) / p;
    float3 w0 = 1.0 - smoothstep(0.0, m, x);
    float3 w2 = step(s0, x);
    float3 w1 = 1.0 - w0 - w2;
    float3 toe = m * pow(abs(x / m), c);
    float3 shoulder = p - (p - s1) * exp(cp * (x - s0));
    float3 linear_part = m + a * (x - m);
    return toe * w0 + linear_part * w1 + shoulder * w2;
}

// AgX with Alwan's default parameters: the SB2383 inset, log2 encoding over [-12.47393, 4.026069], Jed Smith's
// sigmoid (pivot 0.606060571 -> 0.458656, slope 2.4, powers 1.5, the scales derived from them), identity outset
static const float3x3 agx_inset =
{
    0.913500795, 0.044743624, 0.041755581,
    0.080871882, 0.815474287, 0.103653831,
    0.035939723, 0.034284604, 0.929775673
};

// AgX's output before the sRGB EOTF, which its looks grade
float3 agx_encoded(float3 c)
{
    float3 x = mul(agx_inset, max(c, 0.0));
    x = saturate((log2(max(x, 1e-10)) + 12.47393) / (4.026069 + 12.47393));
    const float px = 0.606060571;
    float3 scale = x < px ? -0.522289216 : 0.790467949;
    float3 X = 2.4 * (x - px) / scale;
    float3 h = X / pow(1.0 + pow(abs(X), 1.5), 1.0 / 1.5);
    return saturate(h * scale + 0.458656);
}

float3 agx(float3 c)
{
    return srgb_decode(agx_encoded(c));
}

// An AgX look: Alwan's ASC CDL (slope, power, saturation around Rec.709 luma) on the encoded output
float3 agx_look(float3 c, float3 slope, float power, float saturation)
{
    float3 x = pow(saturate(agx_encoded(c) * slope), power);
    float luma = dot(x, float3(0.2126, 0.7152, 0.0722));
    return srgb_decode(saturate(luma + saturation * (x - luma)));
}

// Khronos PBR Neutral
float3 pbr_neutral(float3 c)
{
    const float start = 0.8 - 0.04;
    const float desaturation = 0.15;
    float x = min(c.r, min(c.g, c.b));
    float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    c -= offset;
    float peak = max(c.r, max(c.g, c.b));
    float3 result = c;
    if (peak >= start)
    {
        const float d = 1.0 - start;
        float new_peak = 1.0 - d * d / (peak + d - start);
        c *= new_peak / peak;
        float g = 1.0 - 1.0 / (desaturation * (peak - new_peak) + 1.0);
        result = lerp(c, new_peak, g);
    }
    return result;
}

// Lottes 2016 with Alwan's defaults: contrast 1.6, shoulder 0.977, white at 8, 0.18 -> 0.267
float3 lottes(float3 c)
{
    const float a = 1.6, d = 0.977, hdr_max = 8.0, mid_in = 0.18, mid_out = 0.267;
    float pa = pow(hdr_max, a), pad = pow(hdr_max, a * d), ma = pow(mid_in, a), mad = pow(mid_in, a * d);
    float b = (-ma + pa * mid_out) / ((pad - mad) * mid_out);
    float k = (pad * ma - pa * mad * mid_out) / ((pad - mad) * mid_out);
    float3 x = max(c, 0.0);
    return saturate(pow(x, a) / (pow(x, a * d) * b + k));
}

// Hable 2010 as Alwan (colour-hdri) writes it, exposure bias 2, white 11.2
float3 hable_curve(float3 x)
{
    const float A = 0.22, B = 0.3, C = 0.1, D = 0.2, E = 0.01, F = 0.3;
    return (x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F) - E / F;
}

float3 hable(float3 c)
{
    return hable_curve(max(c, 0.0) * 2.0) / hable_curve(float3(11.2, 11.2, 11.2));
}

// Narkowicz 2015, fit of the ACES 1 RRT + sRGB ODT
float3 aces_fitted(float3 x)
{
    x = max(x, 0.0);
    return saturate(x * (2.51 * x + 0.03) / (x * (2.43 * x + 0.59) + 0.14));
}

// The display mapper: display-linear Rec.709 out, 1.0 = paper white
float3 display_map(float3 scene)
{
    float s = params.y / params.x;
    int mapper = (int)(params.w + 0.5);
    float3 display = min(scene, s);
    if (mapper == 0)
        display = jp2499(scene);
    else if (mapper == 1)
        display = bt2390(scene);
    else if (mapper == 2)
        display = reinhard(scene);
    else if (mapper == 4)
        display = gran_turismo(max(scene, 0.0), s);
    else if (mapper == 5)
        display = agx(scene / s) * s;
    else if (mapper == 6)
        display = hable(scene / s) * s;
    else if (mapper == 7)
        display = aces_fitted(scene / s) * s;
    else if (mapper == 8)
        display = agx_look(scene / s, float3(1.0, 1.0, 1.0), 1.35, 1.4) * s;
    else if (mapper == 9)
        display = agx_look(scene / s, float3(1.0, 0.9, 0.5), 0.8, 1.3) * s;
    else if (mapper == 10)
        display = pbr_neutral(max(scene, 0.0) / s) * s;
    else if (mapper == 11)
        display = lottes(scene / s) * s;
    return display;
}

float4 ps_main(float4 position : SV_Position) : SV_Target
{
    int3 p = int3(position.xy, 0);
    float4 content = content_plane.Load(p);
    float4 ui = ui_plane.Load(p);
    float3 scene = content.a > 0.0 ? content.rgb / content.a : 0.0;
    float3 display = display_map(scene);
    float3 background = srgb_encode(max(display, 0.0)) * content.a + clear_color.rgb * (1.0 - content.a);
    float3 encoded = ui.rgb + background * (1.0 - ui.a);
    if (params.z < 2.5)
        return float4(saturate(encoded), 1.0);
    float3 nits = srgb_decode(encoded) * params.x;
    if (params.z > 3.5)
        return float4(nits / 80.0, 1.0);
    return float4(pq_encode(mul(rec709_to_rec2020, nits)), 1.0);
}
)";
}

} // extern "C"

#endif // IMPLATFORM_GFX_SUPPORT_HDR
