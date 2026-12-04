#include "bgfx_compute.sh"

IMAGE2D_RW(i_output, rgba8, 0);

NUM_THREADS(1, 1, 1)
void main()
{
    imageStore(i_output, ivec2(0, 0), vec4(0.0, 0.0, 1.0, 1.0));
}
