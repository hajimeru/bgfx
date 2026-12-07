#include "bgfx_shader.sh"

SAMPLER2D(s_drawTexture, 0);
uniform vec4 u_drawColor;

void main()
{
	gl_FragColor = u_drawColor * texture2D(s_drawTexture, vec2(0.5));
}
