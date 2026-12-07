#include "bgfx_shader.sh"

SAMPLER2D(s_probe, 0);

void main()
{
    gl_FragColor = texture2D(s_probe, vec2(0.5, 0.5));
}
