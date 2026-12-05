#include "bgfx_shader.sh"

uniform vec4 u_probeColor;

void main()
{
    gl_FragColor = u_probeColor;
}
