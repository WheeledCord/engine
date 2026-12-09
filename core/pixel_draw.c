/* SPDX-License-Identifier: MPL-2.0 */
#include "pixel_draw.h"
#include <math.h>
#include <stdlib.h>

static bool Valid(Vector2 a, Vector2 b)
{
    return isfinite(a.x) && isfinite(a.y) && isfinite(b.x) && isfinite(b.y) &&
           fabsf(a.x)<8388608 && fabsf(a.y)<8388608 && fabsf(b.x)<8388608 && fabsf(b.y)<8388608 &&
           fabsf(a.x-b.x)<65536 && fabsf(a.y-b.y)<65536;
}
static void Segment(Vector2 a, Vector2 b, bool end, Color colour)
{
    int x=(int)roundf(a.x),y=(int)roundf(a.y),tx=(int)roundf(b.x),ty=(int)roundf(b.y);
    int dx=abs(tx-x),dy=-abs(ty-y),sx=x<tx?1:-1,sy=y<ty?1:-1,error=dx+dy;
    /* Horizontal run merging: consecutive emitted pixels on one row become a single
       DrawRectangle. Runs are maximal in emission order and cover exactly the same pixel
       centres as the per-pixel quads they replace (axis-aligned integer geometry), so coverage,
       draw order and cross-segment double-draws are pixel-identical. The terminal pixel is
       still owned only when end is set: segments own their start, not their end, and only the
       last segment of an open path gets end. */
    int runX=x,runY=y,runW=0;
    for (;;)
    {
        bool last=(x==tx && y==ty);
        if (last && !end) break;
        if (runW && (y!=runY || x!=runX+runW*sx))
        {
            DrawRectangle(sx>0?runX:runX-runW+1,runY,runW,1,colour);
            runW=0;
        }
        if (!runW) { runX=x; runY=y; }
        runW++;
        if (last) break;
        int twice=2*error;
        if (twice>=dy) { error+=dy; x+=sx; }
        if (twice<=dx) { error+=dx; y+=sy; }
    }
    if (runW) DrawRectangle(sx>0?runX:runX-runW+1,runY,runW,1,colour);
}
bool CoreDrawPixelLine(Vector2 a, Vector2 b, Color colour)
{
    if (!Valid(a,b)) return false;
    Segment(a,b,true,colour);
    return true;
}
bool CoreDrawPixelPath(const Vector2 *points, size_t count, bool closed, Color colour)
{
    if (!points || count<2 || count>65536) return false;
    size_t segments=closed?count:count-1;
    for (size_t i=0;i<segments;i++) if (!Valid(points[i],points[(i+1)%count])) return false;
    for (size_t i=0;i<segments;i++) Segment(points[i],points[(i+1)%count],!closed && i==segments-1,colour);
    return true;
}
/* The density dither the sprite bake and the iso fog share, on plain bytes and with no raylib or
   GL call: the same Floyd-Steinberg the bake's DitherFrame runs, specialised to a light straight
   ahead (0,0,1) and the soft shadow band .25 .. .75 (the highlight band 2 .. 3 can never fire on a
   unit normal). The density becomes a normal exactly as the bake quantises it into its byte
   buffer, so the band thresholds land on the same pixels. */
bool PixelDitherDensity(const unsigned char *density, unsigned char *ink, int width, int height)
{
    if (!density || !ink || width<1 || height<1) return false;
    /* Widen before adding the halo: width+2 in int would overflow for width > INT_MAX-2. */
    float *err=calloc(((size_t)width+2)*((size_t)height+2),sizeof *err);
    if (!err) return false;
#define ERR(x, y) err[(size_t)(y)*((size_t)width+2)+(size_t)(x)]
    for (int y=0;y<height;y++)
        for (int x=0;x<width;x++)
        {
            size_t i=(size_t)y*(size_t)width+(size_t)x;
            float z=density[i]==0?0:density[i]==255?-1:-(.25f+.5f*density[i]/255.0f);
            float nx=(unsigned char)roundf((sqrtf(fmaxf(0,1-z*z))*.5f+.5f)*255)/255.0f*2-1;
            float ny=128/255.0f*2-1;
            float nz=(unsigned char)roundf((z*.5f+.5f)*255)/255.0f*2-1;
            float length=sqrtf(nx*nx+ny*ny+nz*nz);
            float dotL=length!=0?nz*(1.0f/length):nz; /* dot(N,(0,0,1)) after normalising */
            bool black=-dotL>=.75f;                  /* hard shadow: flat black, no error carried */
            if (!black && -dotL>=.25f)
            {
                float v=(-dotL-.25f)/(.75f-.25f);
                v=v<0?0:(v>1?1:v);
                float old=v+ERR(x+1,y+1);
                int q=old>=.5f?1:0;
                float e=old-(float)q;
                ERR(x+2,y+1)+=e*7.0f/16.0f;
                ERR(x,y+2)+=e*3.0f/16.0f;
                ERR(x+1,y+2)+=e*5.0f/16.0f;
                ERR(x+2,y+2)+=e*1.0f/16.0f;
                black=q==1;
            }
            /* Endpoints must stay exact even after normal-buffer quantization. */
            ink[i]=density[i]==255||(density[i]>0&&black)?255:0;
        }
#undef ERR
    free(err);
    return true;
}
