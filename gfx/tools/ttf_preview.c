/* 宿主机离线预览：用与 kms-display 完全相同的 stb_truetype 配置渲染一段文本，
 * 输出 PPM，用于在设备上刷入前目视确认字形、字距、抗锯齿是否正常。
 *   cc -O2 -o ttf_preview ttf_preview.c -lm */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define STB_TRUETYPE_IMPLEMENTATION
#include "../third_party/stb_truetype.h"

#define W 900
#define H 260

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "gfx/fonts/DejaVuSans.ttf";
    const char *txt  = argc > 2 ? argv[2] : "RMX2111 SD-BOOT  battery 87%  4.92V";
    int px = argc > 3 ? atoi(argv[3]) : 40;

    FILE *f = fopen(path, "rb");
    if (!f) { perror("font"); return 1; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *ttf = malloc(n);
    if (fread(ttf, 1, n, f) != (size_t)n) { fprintf(stderr,"read\n"); return 1; }
    fclose(f);

    stbtt_fontinfo font;
    if (!stbtt_InitFont(&font, ttf, stbtt_GetFontOffsetForIndex(ttf, 0))) {
        fprintf(stderr, "InitFont failed\n"); return 1;
    }
    /* 背景白、文字黑，便于看清抗锯齿 */
    unsigned char *img = malloc(W*H);
    memset(img, 255, W*H);

    float scale = stbtt_ScaleForPixelHeight(&font, (float)px);
    int asc, desc, lgap;
    stbtt_GetFontVMetrics(&font, &asc, &desc, &lgap);
    int baseline = 30 + (int)(asc * scale);

    int pen = 20;
    for (const unsigned char *p = (const unsigned char*)txt; *p; ) {
        int cp = *p++;
        if (cp >= 0x80) { while ((*p & 0xC0) == 0x80) p++; cp = '?'; }
        int gx0,gy0,gx1,gy1;
        stbtt_GetCodepointBitmapBox(&font, cp, scale, scale, &gx0,&gy0,&gx1,&gy1);
        int gw = gx1-gx0, gh = gy1-gy0;
        if (gw > 0 && gh > 0) {
            unsigned char *b = malloc(gw*gh);
            stbtt_MakeCodepointBitmap(&font, b, gw, gh, gw, scale, scale, cp);
            for (int j=0;j<gh;j++) for (int i=0;i<gw;i++) {
                int x = pen+gx0+i, y = baseline+gy0+j;
                if (x<0||x>=W||y<0||y>=H) continue;
                unsigned int a = b[j*gw+i];
                unsigned int d = img[y*W+x];
                img[y*W+x] = (unsigned char)((0*a + d*(255-a))/255);
            }
            free(b);
        }
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&font, cp, &adv, &lsb);
        pen += (int)(adv*scale);
    }

    FILE *o = fopen("ttf_preview.ppm", "wb");
    fprintf(o, "P5\n%d %d\n255\n", W, H);
    fwrite(img, 1, W*H, o);
    fclose(o);
    printf("wrote ttf_preview.ppm  text_width=%dpx\n", pen-20);
    return 0;
}
