#include "zr_vm_lib_math/complex/norm_order.h"
#include <float.h>
#include <stdio.h>
int main(void) {
    const double sub = nextafter(0.0, 1.0);
    const struct { double x,y,u,v; int expected; } cases[] = {
        {0,-0.0,0,0,0}, {3,4,5,0,0}, {1e200,0,2e200,0,-1},
        {DBL_MAX,DBL_MAX,DBL_MAX,0,1}, {sub,sub,sub,0,1},
        {DBL_MIN,0,sub,0,1}, {INFINITY,0,DBL_MAX,DBL_MAX,1},
        {INFINITY,0,0,-INFINITY,0}, {NAN,1,0,0,0}
    };
    for (size_t i=0;i<sizeof(cases)/sizeof(*cases);i++) {
        int order=zr_complex_norm_order(cases[i].x,cases[i].y,cases[i].u,cases[i].v);
        if (order!=cases[i].expected || zr_complex_norm_order(cases[i].u,cases[i].v,cases[i].x,cases[i].y)!=-order) {
            fprintf(stderr,"complex magnitude comparison failed: case %zu\n",i);return 1;
        }
    }
    return 0;
}
