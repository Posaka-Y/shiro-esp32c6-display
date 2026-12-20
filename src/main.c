// Shiro (white wolf) face for Waveshare ESP32-C6-LCD-1.47
// ST7789 172x320, SPI: MOSI=6 SCLK=7 CS=14 DC=15 RST=21 BL=22, BOOT button=9
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"

#define W 172
#define H 320
static uint16_t fb[W * H];
static esp_lcd_panel_handle_t panel;

static uint16_t C(int r, int g, int b) { // RGB565, byte-swapped for ST7789
    uint16_t v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
    return __builtin_bswap16(v);
}
static void px(int x, int y, uint16_t c) { if (x>=0 && x<W && y>=0 && y<H) fb[y*W+x]=c; }
static void rect(int x0,int y0,int x1,int y1,uint16_t c){
    for(int y=y0;y<=y1;y++) for(int x=x0;x<=x1;x++) px(x,y,c);
}
static void ellipse(int cx,int cy,int rx,int ry,uint16_t c){
    for(int y=cy-ry;y<=cy+ry;y++) for(int x=cx-rx;x<=cx+rx;x++){
        float dx=(float)(x-cx)/rx, dy=(float)(y-cy)/ry;
        if(dx*dx+dy*dy<=1.0f) px(x,y,c);
    }
}
static void tri(int x0,int y0,int x1,int y1,int x2,int y2,uint16_t c){
    int minx=x0<x1?(x0<x2?x0:x2):(x1<x2?x1:x2), maxx=x0>x1?(x0>x2?x0:x2):(x1>x2?x1:x2);
    int miny=y0<y1?(y0<y2?y0:y2):(y1<y2?y1:y2), maxy=y0>y1?(y0>y2?y0:y2):(y1>y2?y1:y2);
    for(int y=miny;y<=maxy;y++) for(int x=minx;x<=maxx;x++){
        int d=(y1-y2)*(x0-x2)+(x2-x1)*(y0-y2); if(!d) continue;
        float a=(float)((y1-y2)*(x-x2)+(x2-x1)*(y-y2))/d;
        float b=(float)((y2-y0)*(x-x2)+(x0-x2)*(y-y2))/d;
        float g=1-a-b;
        if(a>=0&&b>=0&&g>=0) px(x,y,c);
    }
}
static void line(int x0,int y0,int x1,int y1,int thick,uint16_t c){
    int steps=abs(x1-x0)>abs(y1-y0)?abs(x1-x0):abs(y1-y0); if(!steps)steps=1;
    for(int i=0;i<=steps;i++){
        int x=x0+(x1-x0)*i/steps, y=y0+(y1-y0)*i/steps;
        ellipse(x,y,thick,thick,c);
    }
}
// tiny 5x7 font for S H I R O ! Z
static const char *glyph(char ch){
    switch(ch){
    case 'S': return ".###.#....#.....###......#....##...###.";
    case 'H': return "#...##...##...#######...##...##...#";
    case 'I': return ".###...#....#....#....#....#..###.";
    case 'R': return "####.#...##...#####.#.#..#..#.#...#";
    case 'O': return ".###.#...##...##...##...##...#.###.";
    case '!': return "..#....#....#....#....#.........#..";
    case 'Z': return "######....#...#...#...#....#####";
    default: return "...................................";
    }
}
static void text(int x,int y,const char*s,int scale,uint16_t c){
    for(;*s;s++,x+=6*scale){
        const char*g=glyph(*s);
        for(int r=0;r<7;r++) for(int col=0;col<5;col++)
            if(g[r*5+col]=='#') rect(x+col*scale,y+r*scale,x+col*scale+scale-1,y+r*scale+scale-1,c);
    }
}

enum { EX_NORMAL, EX_HAPPY, EX_SLEEPY, EX_SURPRISED, EX_COUNT };

static void draw(int expr, int blink, int bob){
    // background: vertical gradient + stars
    for(int y=0;y<H;y++){
        uint16_t c=C(16,24+y/8,48+y/5);
        for(int x=0;x<W;x++) fb[y*W+x]=c;
    }
    srand(42);
    for(int i=0;i<40;i++) px(rand()%W, rand()%H, C(180,200,230));

    int cx=W/2, cy=158+bob;
    uint16_t white=C(245,247,250), shade=C(205,215,228), pink=C(245,170,185),
             dark=C(35,38,48), blush=C(250,180,190);
    // ears
    tri(cx-62,cy-52, cx-70,cy-118, cx-18,cy-78, white);
    tri(cx+62,cy-52, cx+70,cy-118, cx+18,cy-78, white);
    tri(cx-56,cy-62, cx-61,cy-102, cx-28,cy-76, pink);
    tri(cx+56,cy-62, cx+61,cy-102, cx+28,cy-76, pink);
    // head + cheek fluff
    ellipse(cx,cy,72,80,white);
    ellipse(cx-62,cy+34,22,34,white);
    ellipse(cx+62,cy+34,22,34,white);
    ellipse(cx,cy-58,30,26,white); // forehead tuft base
    tri(cx-16,cy-72, cx,cy-96, cx+16,cy-72, white);
    // muzzle
    ellipse(cx,cy+42,38,30,C(252,252,252));
    ellipse(cx-46,cy+30,13,8,blush);
    ellipse(cx+46,cy+30,13,8,blush);
    // nose
    ellipse(cx,cy+30,11,8,dark);
    line(cx,cy+37,cx,cy+46,1,dark);
    // mouth by expression
    if(expr==EX_HAPPY){
        ellipse(cx,cy+56,14,11,C(150,70,80));
        ellipse(cx,cy+61,9,6,pink);
    } else if(expr==EX_SURPRISED){
        ellipse(cx,cy+58,8,10,C(120,60,70));
    } else if(expr==EX_SLEEPY){
        line(cx-8,cy+52,cx+8,cy+52,2,dark);
    } else {
        // small w mouth
        line(cx,cy+46,cx-10,cy+54,2,dark);
        line(cx-10,cy+54,cx-16,cy+48,2,dark);
        line(cx,cy+46,cx+10,cy+54,2,dark);
        line(cx+10,cy+54,cx+16,cy+48,2,dark);
    }
    // eyes
    int ey=cy-8, ex=34;
    if(blink || expr==EX_SLEEPY){
        line(cx-ex-13,ey,cx-ex+13,ey+3,3,dark);
        line(cx+ex-13,ey+3,cx+ex+13,ey,3,dark);
    } else if(expr==EX_HAPPY){
        // ^ ^ arcs
        line(cx-ex-13,ey+4,cx-ex,ey-8,3,dark);
        line(cx-ex,ey-8,cx-ex+13,ey+4,3,dark);
        line(cx+ex-13,ey+4,cx+ex,ey-8,3,dark);
        line(cx+ex,ey-8,cx+ex+13,ey+4,3,dark);
    } else {
        int r = (expr==EX_SURPRISED)?13:11;
        ellipse(cx-ex,ey,r,r+4,dark);
        ellipse(cx+ex,ey,r,r+4,dark);
        ellipse(cx-ex-4,ey-6,4,5,C(255,255,255));
        ellipse(cx+ex-4,ey-6,4,5,C(255,255,255));
        ellipse(cx-ex+4,ey+6,2,3,C(255,255,255));
        ellipse(cx+ex+4,ey+6,2,3,C(255,255,255));
    }
    // brows for surprised
    if(expr==EX_SURPRISED){
        line(cx-ex-12,ey-24,cx-ex+10,ey-28,2,shade);
        line(cx+ex-10,ey-28,cx+ex+12,ey-24,2,shade);
    }
    if(expr==EX_SLEEPY) text(cx+44,cy-92,"Z",3,C(190,210,255));
    text(cx-44,H-34,"SHIRO",3,C(230,238,255));
    esp_lcd_panel_draw_bitmap(panel,0,0,W,H,fb);
}

void app_main(void){
    spi_bus_config_t bus={.mosi_io_num=6,.miso_io_num=-1,.sclk_io_num=7,
        .quadwp_io_num=-1,.quadhd_io_num=-1,.max_transfer_sz=W*H*2+64};
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST,&bus,SPI_DMA_CH_AUTO));
    esp_lcd_panel_io_handle_t io=NULL;
    esp_lcd_panel_io_spi_config_t io_cfg={
        .dc_gpio_num=15,.cs_gpio_num=14,.pclk_hz=40*1000*1000,
        .lcd_cmd_bits=8,.lcd_param_bits=8,.spi_mode=0,.trans_queue_depth=10};
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST,&io_cfg,&io));
    esp_lcd_panel_dev_config_t dev={.reset_gpio_num=21,
        .rgb_ele_order=LCD_RGB_ELEMENT_ORDER_RGB,.bits_per_pixel=16};
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io,&dev,&panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    esp_lcd_panel_invert_color(panel,true);
    esp_lcd_panel_set_gap(panel,34,0); // 172px glass centred in 240px RAM
    esp_lcd_panel_disp_on_off(panel,true);

    // backlight PWM 40% (Waveshare: keep <=50%)
    ledc_timer_config_t t={.speed_mode=LEDC_LOW_SPEED_MODE,.timer_num=LEDC_TIMER_0,
        .duty_resolution=LEDC_TIMER_10_BIT,.freq_hz=5000,.clk_cfg=LEDC_AUTO_CLK};
    ledc_timer_config(&t);
    ledc_channel_config_t ch={.gpio_num=22,.speed_mode=LEDC_LOW_SPEED_MODE,
        .channel=LEDC_CHANNEL_0,.timer_sel=LEDC_TIMER_0,.duty=410,.hpoint=0};
    ledc_channel_config(&ch);

    gpio_config_t btn={.pin_bit_mask=1ULL<<9,.mode=GPIO_MODE_INPUT,
        .pull_up_en=GPIO_PULLUP_ENABLE};
    gpio_config(&btn);

    int expr=EX_NORMAL, prev_btn=1;
    int64_t next_blink=esp_timer_get_time()+2500000, blink_until=0;
    int frame=0;
    draw(expr,0,0);
    ESP_LOGI("shiro","ready. BOOT button cycles expression");
    while(1){
        int64_t now=esp_timer_get_time();
        int btn_now=gpio_get_level(9);
        if(prev_btn==1 && btn_now==0){
            expr=(expr+1)%EX_COUNT;
            draw(expr,0,0);
            vTaskDelay(pdMS_TO_TICKS(250));
        }
        prev_btn=btn_now;
        if(now>=next_blink && blink_until==0){
            blink_until=now+150000;
            draw(expr,1,0);
        } else if(blink_until && now>=blink_until){
            blink_until=0;
            next_blink=now+2200000+(rand()%1800000);
            draw(expr,0,0);
        }
        // gentle bob every ~600ms when idle (skip while blinking)
        if(!blink_until && (++frame%30)==0){
            draw(expr,0,(frame/30)%2?2:0);
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
