#version 440

// Draws a picture as video codecs deliver it (brightness, and colour at half the resolution) in
// any size. Larger or the same size: bicubic, which keeps edges sharp and gives every pixel back
// unchanged at the same size. Smaller: the average of all pixels a drawn pixel covers, which keeps
// small text readable instead of letting strokes disappear.

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform Sizes {
    vec4 luma;   // width and height of the brightness
    vec4 scale;  // pixels of the picture for each drawn pixel, across and down
};
layout(binding = 1) uniform sampler2D lumaTexture;
layout(binding = 2) uniform sampler2D chromaTexture;

float cubic(float x) {
    x = abs(x);
    if (x < 1.0)
        return (1.5 * x - 2.5) * x * x + 1.0;
    if (x < 2.0)
        return ((-0.5 * x + 2.5) * x - 4.0) * x + 2.0;
    return 0.0;
}

vec4 bicubic(sampler2D source, vec2 uv, vec2 size) {
    vec2 position = uv * size - 0.5;
    vec2 base = floor(position);
    vec2 f = position - base;
    ivec2 last = ivec2(size) - 1;
    vec4 sum = vec4(0.0);
    float total = 0.0;
    for (int j = -1; j <= 2; ++j) {
        for (int i = -1; i <= 2; ++i) {
            float weight = cubic(float(i) - f.x) * cubic(float(j) - f.y);
            sum += weight * texelFetch(source, clamp(ivec2(base) + ivec2(i, j), ivec2(0), last), 0);
            total += weight;
        }
    }
    return sum / total;
}

const int kMostTaps = 8;

vec4 area(sampler2D source, vec2 uv, vec2 size, vec2 covered) {
    ivec2 count = ivec2(clamp(ceil(covered), vec2(1.0), vec2(float(kMostTaps))));
    vec4 sum = vec4(0.0);
    // Loops of a fixed length: some drivers do not cope with others.
    for (int j = 0; j < kMostTaps; ++j) {
        if (j >= count.y)
            break;
        for (int i = 0; i < kMostTaps; ++i) {
            if (i >= count.x)
                break;
            vec2 offset = ((vec2(i, j) + 0.5) / vec2(count) - 0.5) * covered;
            sum += textureLod(source, uv + offset / size, 0.0);
        }
    }
    return sum / float(count.x * count.y);
}

void main() {
    vec2 lumaSize = luma.xy;
    vec2 chromaSize = max(floor(lumaSize / 2.0), vec2(1.0));
    float y;
    vec2 c;
    if (scale.x > 1.0 || scale.y > 1.0) {
        y = area(lumaTexture, v_uv, lumaSize, scale.xy).r;
        c = area(chromaTexture, v_uv, chromaSize, scale.xy * 0.5).rg;
    } else {
        y = bicubic(lumaTexture, v_uv, lumaSize).r;
        c = textureLod(chromaTexture, v_uv, 0.0).rg;
    }
    // BT.709 in limited range, with the numbers of toBgra().
    y = (y * 255.0 - 16.0) * (298.0 / 256.0);
    c = c * 255.0 - 128.0;
    vec3 rgb = vec3(y + c.y * (459.0 / 256.0),
                    y - c.x * (55.0 / 256.0) - c.y * (136.0 / 256.0),
                    y + c.x * (541.0 / 256.0));
    fragColor = vec4(clamp(rgb / 255.0, 0.0, 1.0), 1.0);
}
