/* The GLSL ES lighting shared by pbrdemo and objview: a fragment shader
 * is compiled after PBR_LIGHTING and calls shade(). */
#ifndef PBR_GLSL_H
#define PBR_GLSL_H

/* Colors are linear inside the shader; the output is Reinhard tone mapped and
 * encoded with gamma 2 (a square root), so textures hold square roots too. */
static const char *const PBR_LIGHTING =
    "precision mediump float;\n"
    "uniform vec3 eye;\n"
    "uniform vec3 lightDir;\n"
    "uniform vec3 lightColor;\n"
    "vec3 shade(vec3 n, vec3 p, vec3 albedo, float metal, float rough, float ao) {\n"
    "  vec3 v = normalize(eye - p);\n"
    "  vec3 h = normalize(v + lightDir);\n"
    "  float nl = max(dot(n, lightDir), 0.0);\n"
    "  float nv = max(dot(n, v), 0.001);\n"
    "  float nh = max(dot(n, h), 0.0);\n"
    "  float a = rough * rough;\n"
    "  float a2 = a * a;\n"
    "  float d = nh * nh * (a2 - 1.0) + 1.0;\n"
    "  float spec = a2 / (d * d) * 0.5 / mix(2.0 * nl * nv, nl + nv, a);\n"
    "  float t = 1.0 - max(dot(v, h), 0.0);\n"
    "  float t2 = t * t;\n"
    "  vec3 f0 = mix(vec3(0.04), albedo, metal);\n"
    "  vec3 f = f0 + (1.0 - f0) * (t2 * t2 * t);\n"
    "  vec3 diffuse = albedo * (1.0 - metal);\n"
    "  vec3 color = (diffuse * (1.0 - f) + f * spec) * lightColor * nl;\n"
    /* The environment: a sky over a ground, sharper for smoother surfaces,
     * with Lazarov's fit of the split-sum BRDF table. */
    "  vec3 sky = vec3(0.45, 0.55, 0.75);\n"
    "  vec3 ground = vec3(0.16, 0.12, 0.09);\n"
    "  vec3 r = reflect(-v, n);\n"
    "  vec3 irradiance = mix(ground, sky, n.y * 0.5 + 0.5);\n"
    "  vec3 env = mix(ground, sky, clamp(r.y * (1.0 - a) * 4.0 + 0.5, 0.0, 1.0));\n"
    "  env = mix(env, irradiance, a);\n"
    "  vec4 k = vec4(-1.0, -0.0275, -0.572, 0.022) * rough + vec4(1.0, 0.0425, 1.04, -0.04);\n"
    "  float a004 = min(k.x * k.x, exp2(-9.28 * nv)) * k.x + k.y;\n"
    "  vec2 ab = vec2(-1.04, 1.04) * a004 + k.zw;\n"
    "  color += (diffuse * irradiance + env * (f0 * ab.x + ab.y)) * ao;\n"
    "  color = color / (color + 1.0);\n"
    "  return sqrt(color);\n"
    "}\n";

#endif
