/* GLSL rewriting for OpenGL: a hand-written fragment shader in the games' style (no game data). */
#include "test.h"

#include "gpu/glsl.h"

static const char *src =
    "#version 450\n"
    "#extension GL_ARB_separate_shader_objects : enable\n"
    "#extension GL_NV_separate_texture_types : enable\n"
    "layout( binding = 1, std140 ) uniform params\n"
    "{\n"
    "    vec4 tint;\n"
    "};\n"
    "layout( binding = 0 ) uniform utexture2D indexTex;\n"
    "layout( binding = 0 ) uniform sampler indexSmp;\n"
    "layout( binding = 2 ) uniform texture1D lookupTex;\n"
    "layout( binding = 2 ) uniform sampler lookupSmp;\n"
    "layout( location = 0 ) out vec4 o_Color;\n"
    "void main()\n"
    "{\n"
    "    uint i = texture(usampler2D(indexTex, indexSmp), vec2(0.5)).x;\n"
    "    o_Color = texelFetch(sampler1D( lookupTex , lookupSmp ), int(i), 0) * tint;\n"
    "}\n";

int main(void)
{
    char *out = glsl_for_opengl(src, 1);   /* fragment: bindings move to 16 + n */
    CHECK(out != NULL);
    if (!out) TEST_DONE();
    CHECK(strstr(out, "#extension") == NULL);
    CHECK(strstr(out, "#version 450") == out);
    CHECK(strstr(out, "layout( binding = 17, std140 ) uniform params") != NULL);
    CHECK(strstr(out, "layout( binding = 16 ) uniform usampler2D indexTex;") != NULL);
    CHECK(strstr(out, "layout( binding = 18 ) uniform sampler1D lookupTex;") != NULL);
    CHECK(strstr(out, "uniform sampler ") == NULL);
    CHECK(strstr(out, "texture(indexTex, vec2(0.5))") != NULL);
    CHECK(strstr(out, "texelFetch(lookupTex, int(i), 0)") != NULL);
    free(out);
    TEST_DONE();
}
