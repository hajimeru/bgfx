#include "bgfx_compute.sh"

IMAGE2D_WO(u_output, rgba8, 0);
uniform vec4 u_drawColor;

NUM_THREADS(1, 1, 1)
void main()
{
	imageStore(u_output, ivec2(0, 0), u_drawColor);
}
