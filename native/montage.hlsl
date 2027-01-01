// Draws one picture of montage.c: the clip at its exact place, also between two pixels, so a slow zoom does not shake.
// Brightness and color are two planes, each drawn with a pass of its own. tools/shader.js compiles
// it into montage_shader.h.

cbuffer Values : register(b0) {
    float2 scale, offset;  // from a place in the new picture to one in the clip, in pixels of brightness
    float2 size;           // of the clip
    float2 spacing;        // between the tries where the picture gets smaller
    float2 tries;
    float2 nothing;
    float4 to_light;       // from Y, U, V, 1
    float4 to_u, to_v;
};
Texture2D<float4> lights : register(t0);
Texture2D<float4> colors : register(t1);
SamplerState soft : register(s0);

float4 corner(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1); }

// Catmull-Rom: as sharp as the clip, and exactly the clip where nothing is scaled. Nine reads between pixels do for 16.
float sharp(float2 at) {
    float2 c = floor(at - 0.5) + 0.5, f = at - c;
    float2 a = f * (-0.5 + f * (1 - 0.5 * f)), b = 1 + f * f * (-2.5 + 1.5 * f), d = f * f * (-0.5 + 0.5 * f);
    float2 m = 1 - a - d;
    float2 x0 = (c - 1) / size, x1 = (c + (m - b) / m) / size, x2 = (c + 2) / size;
    float top = lights.SampleLevel(soft, x0, 0).r * a.x + lights.SampleLevel(soft, float2(x1.x, x0.y), 0).r * m.x +
                lights.SampleLevel(soft, float2(x2.x, x0.y), 0).r * d.x;
    float middle = lights.SampleLevel(soft, float2(x0.x, x1.y), 0).r * a.x + lights.SampleLevel(soft, x1, 0).r * m.x +
                   lights.SampleLevel(soft, float2(x2.x, x1.y), 0).r * d.x;
    float low = lights.SampleLevel(soft, float2(x0.x, x2.y), 0).r * a.x + lights.SampleLevel(soft, float2(x1.x, x2.y), 0).r * m.x +
                lights.SampleLevel(soft, x2, 0).r * d.x;
    return top * a.y + middle * m.y + low * d.y;
}

// Color has half the size. Its places are those of the left ones of each two pixels.
float2 color_at(float2 at) { return colors.SampleLevel(soft, (at * 0.5 + float2(0.25, 0)) / (size * 0.5), 0).rg; }

// 1 in the clip, 0 in the black around it, and between them at the border
float inside(float2 at) {
    float2 i = saturate(min(at, size - at) / scale + 0.5);
    return i.x * i.y;
}

float4 light(float4 pixel : SV_Position) : SV_Target {
    float2 at = pixel.xy * scale + offset;
    float y = 0;
    [loop] for (float j = 0; j < tries.y; j++)
        [loop] for (float i = 0; i < tries.x; i++) y += sharp(at + (float2(i, j) - (tries - 1) * 0.5) * spacing);
    y = dot(float4(saturate(y / (tries.x * tries.y)), color_at(at), 1), to_light);
    return lerp(16.0 / 255, y, inside(at));
}

float4 color(float4 pixel : SV_Position) : SV_Target {
    float2 at = float2(pixel.x * 2 - 0.5, pixel.y * 2) * scale + offset;
    float2 c = 0;
    [loop] for (float j = 0; j < tries.y; j++)
        [loop] for (float i = 0; i < tries.x; i++) c += color_at(at + (float2(i, j) - (tries - 1) * 0.5) * spacing * 2);
    float4 yuv = float4(0, c / (tries.x * tries.y), 1);
    return float4(lerp((128.0 / 255).xx, float2(dot(yuv, to_u), dot(yuv, to_v)), inside(at)), 0, 1);
}
