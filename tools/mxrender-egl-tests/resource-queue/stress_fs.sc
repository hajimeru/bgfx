#include <bgfx_shader.sh>

SAMPLER2D(s_stress, 0);

void main()
{
    gl_FragColor = texture2D(s_stress, vec2(0.5, 0.5));
}
