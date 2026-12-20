#version 450

layout(binding = 0) uniform sampler2D s_prev;
layout(binding = 1) uniform sampler2D s_curr;

layout(push_constant) uniform FgParams {
  vec2  invExtent;
  float blendT;
  float pad;
} pc;

layout(location = 0) in  vec2 i_coord;
layout(location = 0) out vec4 o_color;

float luma(vec3 c) {
  return dot(c, vec3(0.299, 0.587, 0.114));
}

// 4-tap bilinear box patch SAD with mild L2 regularization to prevent
// rubbery noise-driven motion vectors in dark horror corridors.
float patchCost(vec2 uv, vec2 halfShiftPx) {
  vec2 d = halfShiftPx * pc.invExtent;
  vec2 o1 = vec2( 1.5,  1.5) * pc.invExtent;
  vec2 o2 = vec2(-1.5,  1.5) * pc.invExtent;
  vec2 pUv = uv - d;
  vec2 cUv = uv + d;

  float s = 0.0;
  s += abs(luma(texture(s_prev, clamp(pUv + o1, 0.0, 1.0)).rgb) - luma(texture(s_curr, clamp(cUv + o1, 0.0, 1.0)).rgb));
  s += abs(luma(texture(s_prev, clamp(pUv - o1, 0.0, 1.0)).rgb) - luma(texture(s_curr, clamp(cUv - o1, 0.0, 1.0)).rgb));
  s += abs(luma(texture(s_prev, clamp(pUv + o2, 0.0, 1.0)).rgb) - luma(texture(s_curr, clamp(cUv + o2, 0.0, 1.0)).rgb));
  s += abs(luma(texture(s_prev, clamp(pUv - o2, 0.0, 1.0)).rgb) - luma(texture(s_curr, clamp(cUv - o2, 0.0, 1.0)).rgb));
  return 0.25 * s + 0.016 * (length(halfShiftPx) / 10.0);
}

void main() {
  vec2 uv = clamp(i_coord, vec2(0.0), vec2(1.0));
  vec3 prev0 = texture(s_prev, uv).rgb;
  vec3 curr0 = texture(s_curr, uv).rgb;

  // 1) Global 5-point scene-cut / flash detector: snap cleanly to curr on cuts.
  float cutDiff = 0.0;
  cutDiff += abs(luma(texture(s_prev, vec2(0.25, 0.25)).rgb) - luma(texture(s_curr, vec2(0.25, 0.25)).rgb));
  cutDiff += abs(luma(texture(s_prev, vec2(0.75, 0.25)).rgb) - luma(texture(s_curr, vec2(0.75, 0.25)).rgb));
  cutDiff += abs(luma(texture(s_prev, vec2(0.50, 0.50)).rgb) - luma(texture(s_curr, vec2(0.50, 0.50)).rgb));
  cutDiff += abs(luma(texture(s_prev, vec2(0.25, 0.75)).rgb) - luma(texture(s_curr, vec2(0.25, 0.75)).rgb));
  cutDiff += abs(luma(texture(s_prev, vec2(0.75, 0.75)).rgb) - luma(texture(s_curr, vec2(0.75, 0.75)).rgb));
  if (cutDiff * 0.2 > 0.22) {
    o_color = vec4(curr0, 1.0);
    return;
  }

  // 2) Static / HUD / subtitle / letterbox lock: zero motion wobble on UI & text.
  float staticErr = patchCost(uv, vec2(0.0));
  if (staticErr < 0.016) {
    o_color = vec4(mix(prev0, curr0, pc.blendT), 1.0);
    return;
  }

  // 3) Bounded 2-stage coarse-to-fine symmetric diamond motion search (max +-19 px full-frame).
  vec2 bestD = vec2(0.0);
  float bestCost = staticErr;

  const vec2 dirs[8] = vec2[8](
    vec2( 1.0,  0.0), vec2(-1.0,  0.0), vec2( 0.0,  1.0), vec2( 0.0, -1.0),
    vec2( 0.7071,  0.7071), vec2(-0.7071,  0.7071),
    vec2( 0.7071, -0.7071), vec2(-0.7071, -0.7071)
  );

  for (int i = 0; i < 8; i++) {
    vec2 d1 = dirs[i] * 4.5;
    float c1 = patchCost(uv, d1);
    if (c1 < bestCost) { bestCost = c1; bestD = d1; }

    vec2 d2 = dirs[i] * 9.5;
    float c2 = patchCost(uv, d2);
    if (c2 < bestCost) { bestCost = c2; bestD = d2; }
  }

  // Fine diamond refinement around best coarse vector.
  const vec2 fine[4] = vec2[4](
    vec2( 1.5,  0.0), vec2(-1.5,  0.0), vec2( 0.0,  1.5), vec2( 0.0, -1.5)
  );
  vec2 baseD = bestD;
  for (int i = 0; i < 4; i++) {
    vec2 df = baseD + fine[i];
    float cf = patchCost(uv, df);
    if (cf < bestCost) { bestCost = cf; bestD = df; }
  }

  // 4) Confidence-gated bidirectional warp: prevents jello on disocclusions & thin edges.
  vec2 fullV = (2.0 * bestD) * pc.invExtent;
  vec3 pPrev = texture(s_prev, clamp(uv - fullV * pc.blendT, vec2(0.0), vec2(1.0))).rgb;
  vec3 pCurr = texture(s_curr, clamp(uv + fullV * (1.0 - pc.blendT), vec2(0.0), vec2(1.0))).rgb;

  float warpErr = abs(luma(pPrev) - luma(pCurr));
  float gain = clamp((staticErr - warpErr) / (staticErr + 0.025), 0.0, 1.0);
  float conf = smoothstep(0.15, 0.58, gain) * (1.0 - smoothstep(0.07, 0.20, warpErr));

  // During a fast pan, a symmetric search can pair two unrelated dark texels
  // on opposite sides of a light. A low midpoint error alone then removes
  // highlights every other frame. Require the same displacement to explain
  // both unwarped endpoints as well, otherwise keep the temporal blend.
  vec3 currAtPrev = textureLod(s_curr, clamp(uv + fullV, 0.0, 1.0), 0.0).rgb;
  vec3 prevAtCurr = textureLod(s_prev, clamp(uv - fullV, 0.0, 1.0), 0.0).rgb;
  float endpointErr = max(abs(luma(prev0 - currAtPrev)), abs(luma(curr0 - prevAtCurr)));
  conf *= 1.0 - smoothstep(0.025, 0.085, endpointErr);
  conf *= 1.0 - smoothstep(0.018, 0.055, bestCost);

  vec3 warped = mix(pPrev, pCurr, pc.blendT);
  vec3 fallback = mix(prev0, curr0, pc.blendT);
  // Keep alpha=1.0 for Android opaque surface / Recents invariant.
  o_color = vec4(mix(fallback, warped, conf), 1.0);
}
