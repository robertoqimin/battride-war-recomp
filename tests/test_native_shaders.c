/* Writes the pixel and vertex shaders the engine builds for every native program it has
 * (the hand-written ones, the local tables when present, and a made-up one
 * that fetches a cube), with and without a shadow unit, for
 * test_native_shaders.sh to compile. */
#include "../port/graphics/rsx_engine_bridge.c"

static int write_ps(const char* dir, int k, const char* tag, const char* text)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%03d-%s.frag", dir, k, tag);
    FILE* f = fopen(path, "w");
    if (!f) return 1;
    fputs(text, f);
    return fclose(f) != 0;
}

int main(int argc, char** argv)
{
    static char ps[65536];
    static const eng_native_program made_up = { 1, "cube",
        "o.t0 = CU8(input.tc1.xyz) * T0(input.tc0) * TP3(input.tc2) * S(0, uv) * L(uv, 0.0);\n"
        "    o.t1 = float4(SL0(uv, 1.0).xyz, C[1].x);", 2, 0xFF, 0 };
    rsx_be_render_state rs = { 0 };
    rsx_fp_shadow_desc shadow[RSX_DSP_NUM_TEXTURES] = { { 0 } };
    if (argc < 2) return 2;
    shadow[3].enabled = 1; shadow[3].linear = 1; shadow[3].func = 4;
    if (eng_native_cubes(&made_up) != 0x100u) return fprintf(stderr, "cube units %X\n", eng_native_cubes(&made_up)), 1;
    for (u32 i = 0; i <= ENG_NATIVE_PROGRAMS; i++) {
        const eng_native_program* p = i < ENG_NATIVE_PROGRAMS ? &kEngNativePrograms[i] : &made_up;
        for (int s = 0; s < 2; s++) {
            if (!eng_native_ps(ps, sizeof ps, p, 256, 0xFFFFu, shadow, s ? 8u : 0u, &rs))
                return fprintf(stderr, "'%s' does not fit\n", p->name), 1;
            /* the backend finds the cube units by the declaration */
            if ((strstr(ps, "TextureCube rsx_tex8 ") != NULL) != (eng_native_cubes(p) == 0x100u)) return 1;
            if (write_ps(argv[1], (int)i, s ? "shadow" : "plain", ps)) return 1;
        }
    }
    for (u32 i = 0; i < ENG_NATIVE_VERTEX_PROGRAMS; i++) {
        if (!eng_native_vs(ps, sizeof ps, &kEngNativeVertexPrograms[i], 0xFFFFu, 0xFu)) return 1;
        char path[512];
        snprintf(path, sizeof path, "%s/%03u.vert", argv[1], i);
        FILE* f = fopen(path, "w");
        if (!f || fputs(ps, f) < 0 || fclose(f)) return 1;
    }
    printf("%u programs\n", (unsigned)ENG_NATIVE_PROGRAMS + 1u);
    return 0;
}
