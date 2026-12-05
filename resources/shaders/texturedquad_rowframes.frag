#version 440

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 fragColor;

layout(binding = 1) uniform sampler2D tex;
layout(binding = 2) uniform sampler2D rowFrequencyFrame;
layout(binding = 3) uniform sampler2D supplementalTex;

layout(std140, binding = 0) uniform Uniforms {
    float rowOffset;
    float targetCenterOffsetMhz;
    float targetBandwidthMhz;
    float rowFrequencyFrames;
    float scrollSampleOffsetUnit;
    float texelHeightUnit;
    float waterfallRows;
    // MicronSDR branch, build 989 (was padding7): the fraction of a row's
    // supplemental texture at its left holding synthetic noise (Micron rows,
    // MicronSDR's WF_STRIP); 0 = none.
    float noiseStripFrac;
    // The palette's t=0 colour (SpectrumWidget::waterfallFloorRgb()). Every
    // "no data here" exit below returns it rather than black, so the GPU
    // pipeline agrees with the CPU fills by construction instead of by
    // parallel edits. Glacier (#5670) is the first palette where the two
    // differ visibly.
    vec4 floorColor;
};

vec4 sampleWaterfallSourceAge(float sourceAge, float unit, float rows)
{
    // The source age is logical waterfall history, not a physical ring row.
    // Clamp it before applying the write-row origin so the cubic kernel cannot
    // alias the opposite end of the ring at either history boundary.
    float clampedAge = clamp(sourceAge, 0.0, rows - 1.0);
    float rowY = fract(rowOffset + (clampedAge + 0.5) * unit);
    vec4 rowFrame = texture(rowFrequencyFrame, vec2(0.5, rowY));
    if (rowFrame.y <= 0.0) {
        return floorColor;
    }
    float sourceU = 0.5 + (targetCenterOffsetMhz - rowFrame.x) / rowFrame.y
        + (v_uv.x - 0.5) * targetBandwidthMhz / rowFrame.y;
    if (sourceU >= 0.0 && sourceU <= 1.0) {
        return texture(tex, vec2(sourceU, rowY));
    }
    if (rowFrame.w > 0.0) {
        float supplementalU =
            0.5 + (targetCenterOffsetMhz - rowFrame.z) / rowFrame.w
            + (v_uv.x - 0.5) * targetBandwidthMhz / rowFrame.w;
        if (supplementalU >= 0.0 && supplementalU <= 1.0) {
            return texture(supplementalTex, vec2(supplementalU, rowY));
        }
        // Build 989: where no row reaches, a pixel of the row's noise strip
        // picked at random (by column and row) -- not the palette floor.
        if (noiseStripFrac > 0.0) {
            // A sin-free hash (Dave Hoskins' hash12): stable on every GPU.
            // Build 990: keyed by the place in the ROW's own frequency frame,
            // not by the screen column -- the noise moves with the row when
            // dragged. Build 991: cells of 1/4096 of the row (textureSize is
            // not in GLSL ES 1.00, one of the targets qsb bakes for).
            vec2 p = vec2(floor(supplementalU * 4096.0), floor(rowY * 4096.0));
            vec3 p3 = fract(vec3(p.xyx) * 0.1031);
            p3 += dot(p3, p3.yzx + 33.33);
            float h = fract((p3.x + p3.y) * p3.z);
            return texture(supplementalTex, vec2(h * noiseStripFrac, rowY));
        }
    }
    return floorColor;
}

void main()
{
    // Terminate the logical bottom edge instead of allowing the four-row
    // reconstruction kernel to wrap the newest row into a one-pixel echo.
    if (v_uv.y >= 1.0 - texelHeightUnit) {
        fragColor = floorColor;
        return;
    }

    // Every physical ring row retains the frequency frame in which it was
    // rasterized. Reconstruct four adjacent rows independently so each sample
    // is remapped through its own frame while the vertical motion remains
    // phase-stable instead of alternating sharp/blurred.
    float unit = max(texelHeightUnit, 0.000001);
    float rows = max(waterfallRows, 1.0);
    float logicalTexel =
        (v_uv.y + scrollSampleOffsetUnit) / unit - 0.5;
    float base = floor(logicalTexel);
    float f = fract(logicalTexel);
    float f2 = f * f;
    float f3 = f2 * f;
    float w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    float w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    float w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
    float w3 = f3 / 6.0;
    fragColor =
          sampleWaterfallSourceAge(base - 1.0, unit, rows) * w0
        + sampleWaterfallSourceAge(base,       unit, rows) * w1
        + sampleWaterfallSourceAge(base + 1.0, unit, rows) * w2
        + sampleWaterfallSourceAge(base + 2.0, unit, rows) * w3;
}
