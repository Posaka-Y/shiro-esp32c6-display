// Weather + clock display v2.1 for Waveshare ESP32-C6-LCD-1.47
// ST7789 172x320 panel shown landscape 320x172 (software rotation),
// SPI: MOSI=6 SCLK=7 CS=14 DC=15 RST=21 BL=22, BOOT button=9
// Main: weather + clock. BOOT short press: weather detail -> clock/info detail -> main.
// 10s idle returns to main. BOOT long press (>2s): erase saved Wi-Fi and restart.
// First boot: SoftAP "Shiro-Setup" + QR code on screen + captive portal web
// form at 192.168.4.1, credentials in NVS. (v2.1)
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_crt_bundle.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "lwip/sockets.h"
#include "qr_v3.h"

// Landscape 320x172 logical screen, software-rotated into the portrait
// 172x320 panel buffer (panel config/gap unchanged from verified v1/v2,
// so no MADCTL rotation guesswork). Set LANDSCAPE_FLIP 1 if upside down.
#define W 320
#define H 172
#define PW 172
#define PH 320
#define LANDSCAPE_FLIP 0
static uint16_t fb[PW * PH];
static esp_lcd_panel_handle_t panel;
static const char *TAG = "wxclock";

// ---------- shared state ----------
typedef struct {
    int valid;
    float temp, tmax, tmin, humidity, wind;
    int code;
    int precip_max;
    int hour[6];
    float htemp[6];
    int hprecip[6];
    int hcode[6];
    int nhours;
    char updated[8]; // HH:MM
} weather_t;

static weather_t g_wx;
static SemaphoreHandle_t g_lock;
static volatile int g_wifi_connected = 0;
static volatile int g_setup_mode = 0;
static volatile int g_ntp_synced = 0;
static char g_ssid[33] = "";
static char g_ip[20] = "-";
static int g_rssi = 0;
static double g_lat = 35.18, g_lon = 136.91; // fallback: Nagoya
static char g_city[32] = "NAGOYA (FALLBACK)";
static volatile int g_loc_override = 0; // user-set lat/lon in NVS wins over IP geoloc
// setup QR cache: payload "WIFI:T:nopass;S:Shiro-Setup;;" (29 chars)
// byte mode ECC-M -> version 3, 29x29 modules (see qr_v3.h)
#define QR_MAX QR_V3_SIZE
static uint8_t g_qr[QR_MAX * QR_MAX];
static int g_qr_size = 0; // modules per side, 0 = not generated / failed

// ---------- drawing primitives ----------
static uint16_t C(int r, int g, int b) {
    uint16_t v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
    return __builtin_bswap16(v);
}
#define COL_BG_TOP   C(10,18,38)
#define COL_WHITE    C(240,245,252)
#define COL_DIM      C(150,168,195)
#define COL_ACCENT   C(90,200,250)
#define COL_WARM     C(255,190,80)
#define COL_RAIN     C(110,180,255)
#define COL_LINE     C(55,75,110)

static void px(int x, int y, uint16_t c) {
    if (x<0 || x>=W || y<0 || y>=H) return;
#if LANDSCAPE_FLIP
    fb[x*PW + (PW-1-y)] = c;
#else
    fb[(PH-1-x)*PW + y] = c;
#endif
}
static void rect(int x0,int y0,int x1,int y1,uint16_t c){
    for(int y=y0;y<=y1;y++) for(int x=x0;x<=x1;x++) px(x,y,c);
}
static void ellipse(int cx,int cy,int rx,int ry,uint16_t c){
    if(rx<=0||ry<=0) return;
    for(int y=cy-ry;y<=cy+ry;y++) for(int x=cx-rx;x<=cx+rx;x++){
        float dx=(float)(x-cx)/rx, dy=(float)(y-cy)/ry;
        if(dx*dx+dy*dy<=1.0f) px(x,y,c);
    }
}
static void line(int x0,int y0,int x1,int y1,int thick,uint16_t c){
    int steps=abs(x1-x0)>abs(y1-y0)?abs(x1-x0):abs(y1-y0); if(!steps)steps=1;
    for(int i=0;i<=steps;i++){
        int x=x0+(x1-x0)*i/steps, y=y0+(y1-y0)*i/steps;
        ellipse(x,y,thick,thick,c);
    }
}
static void ring(int cx,int cy,int r,int thick,uint16_t c){
    for(int y=cy-r-thick;y<=cy+r+thick;y++) for(int x=cx-r-thick;x<=cx+r+thick;x++){
        float d=sqrtf((float)(x-cx)*(x-cx)+(float)(y-cy)*(y-cy));
        if(d>=r-thick && d<=r+thick) px(x,y,c);
    }
}
static void bg(void){
    for(int y=0;y<H;y++){
        uint16_t c=C(10,18+y/8,38+y/4);
        for(int x=0;x<W;x++) px(x,y,c);
    }
}
static void flush(void){ esp_lcd_panel_draw_bitmap(panel,0,0,PW,PH,fb); }

// ---------- 5x7 font (uppercase) ----------
static const char *glyph(char ch){
    if(ch>='a'&&ch<='z') ch-=32;
    switch(ch){
    case 'A': return ".###.#...##...#######...##...##...#";
    case 'B': return "####.#...##...#####.#...##...#####.";
    case 'C': return ".###.#...##....#....#....#...#.###.";
    case 'D': return "###..#..#.#...##...##...##..#.###..";
    case 'E': return "#####.#....#....####.#....#....#####";
    case 'F': return "#####.#....#....####.#....#....#....";
    case 'G': return ".###.#...##....#.####...##...#.###.";
    case 'H': return "#...##...##...#######...##...##...#";
    case 'I': return ".###...#....#....#....#....#..###.";
    case 'J': return "..###...#....#....#....##..#..##..";
    case 'K': return "#...##..#.#.#..##...#.#..#..#.#...#";
    case 'L': return "#....#....#....#....#....#....#####";
    case 'M': return "#...###.###.#.##.#.##...##...##...#";
    case 'N': return "#...###..###.#.##..###...##...##...#";
    case 'O': return ".###.#...##...##...##...##...#.###.";
    case 'P': return "####.#...##...#####.#....#....#....";
    case 'Q': return ".###.#...##...##...##.#.##..#..##.#";
    case 'R': return "####.#...##...#####.#.#..#..#.#...#";
    case 'S': return ".###.#....#.....###......#....#.###.";
    case 'T': return "#####..#....#....#....#....#....#..";
    case 'U': return "#...##...##...##...##...##...#.###.";
    case 'V': return "#...##...##...##...##...#.#.#...#..";
    case 'W': return "#...##...##...##.#.##.#.###.###...#";
    case 'X': return "#...#.#.#...#....#....#...#.#.#...#";
    case 'Y': return "#...##...#.#.#...#....#....#....#..";
    case 'Z': return "#####....#...#...#...#....#....#####";
    case '0': return ".###.#..###.#.###..##...##...#.###.";
    case '1': return "..#...##....#....#....#....#..###.";
    case '2': return ".###.#...#....#...#...#...#....#####";
    case '3': return "#####...#...#....###......#....#.###.";
    case '4': return "...#...##..#.#.#..#.#####...#....#..";
    case '5': return "#####.#....####.....#....##...#.###.";
    case '6': return ".###.#....#....####.#...##...#.###.";
    case '7': return "#####....#...#....#....#....#....#..";
    case '8': return ".###.#...##...#.###.#...##...#.###.";
    case '9': return ".###.#...##...#.####....#....#.###.";
    case ':': return ".......#....#...........#....#......";
    case '.': return "............................##...##.";
    case '-': return "...............#####...............";
    case '/': return "....#....#...#...#...#...#....#....";
    case '%': return "##..###.#....#...#...#...#.###..##.";
    case '+': return "..........#....#..#####..#....#.....";
    case '(': return "...#...#...#....#....#.....#.....#.";
    case ')': return ".#.....#.....#....#....#...#...#....";
    case '!': return "..#....#....#....#....#.........#..";
    case '?': return ".###.#...#....#...#...#.........#..";
    case '_': return "..............................#####";
    default:  return "...................................";
    }
}
static int text_w(const char*s,int scale){ int n=strlen(s); return n? n*6*scale-scale : 0; }
static void text(int x,int y,const char*s,int scale,uint16_t c){
    for(;*s;s++,x+=6*scale){
        const char*g=glyph(*s);
        for(int r=0;r<7;r++) for(int col=0;col<5;col++)
            if(g[r*5+col]=='#') rect(x+col*scale,y+r*scale,x+col*scale+scale-1,y+r*scale+scale-1,c);
    }
}
static void text_c(int y,const char*s,int scale,uint16_t c){
    text((W-text_w(s,scale))/2,y,s,scale,c);
}
static void text_cx(int cx,int y,const char*s,int scale,uint16_t c){
    text(cx-text_w(s,scale)/2,y,s,scale,c);
}

// seven-segment style big digits
static const uint8_t segmap[10]={0x3F,0x06,0x5B,0x4F,0x66,0x6D,0x7D,0x07,0x7F,0x6F};
static void seg_digit(int x,int y,int w,int h,int d,uint16_t c){
    int t=w/5; if(t<3)t=3;
    uint8_t s=segmap[d%10];
    if(s&0x01) rect(x+t/2,y,x+w-t/2,y+t-1,c);                 // a
    if(s&0x02) rect(x+w-t,y+t/2,x+w-1,y+h/2,c);               // b
    if(s&0x04) rect(x+w-t,y+h/2,x+w-1,y+h-t/2,c);             // c
    if(s&0x08) rect(x+t/2,y+h-t,x+w-t/2,y+h-1,c);             // d
    if(s&0x10) rect(x,y+h/2,x+t-1,y+h-t/2,c);                 // e
    if(s&0x20) rect(x,y+t/2,x+t-1,y+h/2,c);                   // f
    if(s&0x40) rect(x+t/2,y+h/2-t/2,x+w-t/2,y+h/2+t/2-1,c);   // g
}
static void big_time(int x,int y,int hh,int mm,uint16_t c){
    int dw=30,dh=54,gap=6,cw=10;
    seg_digit(x,y,dw,dh,hh/10,c); x+=dw+gap;
    seg_digit(x,y,dw,dh,hh%10,c); x+=dw+gap;
    ellipse(x+cw/2,y+dh/3,3,3,c);
    ellipse(x+cw/2,y+2*dh/3,3,3,c);
    x+=cw+gap;
    seg_digit(x,y,dw,dh,mm/10,c); x+=dw+gap;
    seg_digit(x,y,dw,dh,mm%10,c);
}

// ---------- weather code helpers ----------
static const char* wx_text(int code){
    if(code==0) return "CLEAR";
    if(code==1) return "MOSTLY CLEAR";
    if(code==2) return "PARTLY CLOUDY";
    if(code==3) return "OVERCAST";
    if(code==45||code==48) return "FOG";
    if(code>=51&&code<=57) return "DRIZZLE";
    if(code>=61&&code<=67) return "RAIN";
    if(code>=71&&code<=77) return "SNOW";
    if(code>=80&&code<=82) return "SHOWERS";
    if(code==85||code==86) return "SNOW SHOWERS";
    if(code>=95) return "THUNDERSTORM";
    return "UNKNOWN";
}
static const char* wx_short(int code){
    if(code==0) return "CLR";
    if(code<=2) return "SUN";
    if(code==3) return "CLD";
    if(code==45||code==48) return "FOG";
    if(code>=51&&code<=57) return "DRZ";
    if(code>=61&&code<=67) return "RAIN";
    if(code>=71&&code<=77) return "SNOW";
    if(code>=80&&code<=82) return "SHWR";
    if(code==85||code==86) return "SNOW";
    if(code>=95) return "THND";
    return "---";
}
static void draw_cloud(int cx,int cy,int s,uint16_t c){
    ellipse(cx-s,cy+s/3,s,s*2/3,c);
    ellipse(cx+s,cy+s/3,s,s*2/3,c);
    ellipse(cx,cy-s/4,s*5/4,s,c);
    rect(cx-s*2,cy+s/3,cx+s*2,cy+s*2/3,c);
}
static void draw_sun(int cx,int cy,int r){
    for(int i=0;i<8;i++){
        float a=i*3.14159f/4;
        line(cx+(int)(cosf(a)*(r+4)),cy+(int)(sinf(a)*(r+4)),
             cx+(int)(cosf(a)*(r+11)),cy+(int)(sinf(a)*(r+11)),2,COL_WARM);
    }
    ellipse(cx,cy,r,r,COL_WARM);
}
static void draw_wx_icon(int cx,int cy,int code,int big){
    int s=big?16:9;
    if(code==0){ draw_sun(cx,cy,big?20:12); return; }
    if(code==1||code==2){
        draw_sun(cx-s,cy-s/2,big?13:8);
        draw_cloud(cx+s/2,cy+s/2,s,C(210,222,238));
        return;
    }
    if(code==45||code==48){
        for(int i=0;i<4;i++) line(cx-s*2,cy-s+i*s*2/3,cx+s*2,cy-s+i*s*2/3,2,COL_DIM);
        return;
    }
    draw_cloud(cx,cy-s/3,s,C(205,218,235));
    if((code>=51&&code<=67)||(code>=80&&code<=82)){
        int n=(code>=65||code==82)?4:3;
        for(int i=0;i<n;i++){
            int x=cx-s*3/2+i*s;
            line(x,cy+s,x-4,cy+s*2,2,COL_RAIN);
        }
    } else if((code>=71&&code<=77)||code==85||code==86){
        for(int i=0;i<4;i++){
            int x=cx-s*3/2+i*s, y=cy+s*3/2;
            line(x-4,y,x+4,y,1,COL_WHITE);
            line(x,y-4,x,y+4,1,COL_WHITE);
        }
    } else if(code>=95){
        // lightning bolt
        line(cx+4,cy+s/2,cx-6,cy+s*3/2,3,COL_WARM);
        line(cx-6,cy+s*3/2,cx+2,cy+s*3/2,3,COL_WARM);
        line(cx+2,cy+s*3/2,cx-4,cy+s*5/2,3,COL_WARM);
    }
}

// ---------- HTTP fetch helper ----------
typedef struct { char *buf; int len; int cap; } http_buf_t;
static esp_err_t http_evt(esp_http_client_event_t *e){
    if(e->event_id==HTTP_EVENT_ON_DATA){
        http_buf_t *b=(http_buf_t*)e->user_data;
        if(b->len+e->data_len+1>b->cap){
            int ncap=(b->len+e->data_len+1)*2;
            if(ncap>131072) return ESP_FAIL;
            char *nb=realloc(b->buf,ncap);
            if(!nb) return ESP_FAIL;
            b->buf=nb; b->cap=ncap;
        }
        memcpy(b->buf+b->len,e->data,e->data_len);
        b->len+=e->data_len;
        b->buf[b->len]=0;
    }
    return ESP_OK;
}
static char* http_get(const char*url,int https){
    http_buf_t b={0};
    esp_http_client_config_t cfg={
        .url=url,.event_handler=http_evt,.user_data=&b,
        .timeout_ms=15000,.buffer_size=2048,
    };
    if(https) cfg.crt_bundle_attach=esp_crt_bundle_attach;
    esp_http_client_handle_t cl=esp_http_client_init(&cfg);
    if(!cl) return NULL;
    esp_err_t err=esp_http_client_perform(cl);
    int status=esp_http_client_get_status_code(cl);
    esp_http_client_cleanup(cl);
    if(err!=ESP_OK||status!=200||!b.buf){
        ESP_LOGW(TAG,"GET %s -> err=%s status=%d",url,esp_err_to_name(err),status);
        free(b.buf);
        return NULL;
    }
    return b.buf;
}

// minimal JSON extraction (ESP-IDF 6 no longer bundles cJSON)
static const char* jfind(const char*j,const char*key){
    char pat[64]; snprintf(pat,sizeof(pat),"\"%s\":",key);
    const char*p=strstr(j,pat);
    return p?p+strlen(pat):NULL;
}
static double jnum_at(const char*p,double dflt){
    if(!p) return dflt;
    while(*p==' '||*p=='\t') p++;
    if(strncmp(p,"null",4)==0) return dflt;
    return strtod(p,NULL);
}
static double jnum(const char*j,const char*k,double dflt){ return jnum_at(jfind(j,k),dflt); }
// parse nth element of array starting at p (points just after '['); returns value or dflt
static double jarr_num(const char*p,int idx,double dflt){
    if(!p) return dflt;
    for(int i=0;i<idx;i++){
        p=strchr(p,',');
        if(!p) return dflt;
        p++;
    }
    return jnum_at(p,dflt);
}
static int jarr_str(const char*p,int idx,char*out,size_t cap){
    if(!p) return 0;
    for(int i=0;i<=idx;i++){
        p=strchr(p,'"');
        if(!p) return 0;
        p++;
        if(i==idx){
            const char*e=strchr(p,'"');
            if(!e) return 0;
            size_t n=(size_t)(e-p); if(n>=cap)n=cap-1;
            memcpy(out,p,n); out[n]=0;
            return 1;
        }
        p=strchr(p,'"');
        if(!p) return 0;
        p++;
    }
    return 0;
}

static void fetch_geoloc(void){
    if(g_loc_override){
        ESP_LOGI(TAG,"location override %.4f %.4f %s, skipping IP geoloc",g_lat,g_lon,g_city);
        return;
    }
    char *r=http_get("http://ip-api.com/json/?fields=status,lat,lon,city,countryCode",0);
    if(!r){ ESP_LOGW(TAG,"geoloc failed, using fallback"); return; }
    char status[16]={0},city[32]={0},cc[8]={0};
    const char*p=jfind(r,"status");
    if(p) jarr_str(p-1,0,status,sizeof(status));
    p=jfind(r,"countryCode");
    if(p) jarr_str(p-1,0,cc,sizeof(cc));
    double lat=jnum(r,"lat",0),lon=jnum(r,"lon",0);
    // guard: user is in Japan; a foreign IP-geoloc result (e.g. Brazil via
    // some ISP/VPN egress) is worse than the Nagoya fallback
    int in_japan = (lat>=20.0&&lat<=46.0&&lon>=122.0&&lon<=154.0);
    if(strcmp(status,"success")==0 && in_japan && (cc[0]==0||strcmp(cc,"JP")==0)){
        g_lat=lat;
        g_lon=lon;
        p=jfind(r,"city");
        if(p&&jarr_str(p-1,0,city,sizeof(city))&&city[0]){
            strncpy(g_city,city,sizeof(g_city)-1);
            for(char*q=g_city;*q;q++) if(*q>='a'&&*q<='z') *q-=32;
        }
        ESP_LOGI(TAG,"geoloc %.3f %.3f %s",g_lat,g_lon,g_city);
    } else {
        ESP_LOGW(TAG,"geoloc rejected (status=%s cc=%s %.2f %.2f), using Nagoya fallback",
            status,cc,lat,lon);
    }
    free(r);
}

static void fetch_weather(void){
    char url[512];
    snprintf(url,sizeof(url),
        "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
        "&current=temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m"
        "&hourly=temperature_2m,precipitation_probability,weather_code"
        "&daily=temperature_2m_max,temperature_2m_min,precipitation_probability_max"
        "&timezone=Asia%%2FTokyo&forecast_days=2",g_lat,g_lon);
    char *r=http_get(url,1);
    if(!r) return;
    weather_t w; memset(&w,0,sizeof(w));
    const char*cur=jfind(r,"current");
    const char*hourly=jfind(r,"hourly");
    const char*daily=jfind(r,"daily");
    if(cur){
        w.temp=jnum(cur,"temperature_2m",0);
        w.humidity=jnum(cur,"relative_humidity_2m",0);
        w.code=(int)jnum(cur,"weather_code",0);
        w.wind=jnum(cur,"wind_speed_10m",0);
        w.valid=1;
    }
    if(daily){
        const char*p;
        p=jfind(daily,"temperature_2m_max"); if(p) w.tmax=jarr_num(p+1,0,0);
        p=jfind(daily,"temperature_2m_min"); if(p) w.tmin=jarr_num(p+1,0,0);
        p=jfind(daily,"precipitation_probability_max"); if(p) w.precip_max=(int)jarr_num(p+1,0,0);
    }
    if(hourly){
        const char*ht=jfind(hourly,"time");
        const char*htemp=jfind(hourly,"temperature_2m");
        const char*hpp=jfind(hourly,"precipitation_probability");
        const char*hcode=jfind(hourly,"weather_code");
        time_t now=time(NULL); struct tm lt; localtime_r(&now,&lt);
        char prefix[32];
        snprintf(prefix,sizeof(prefix),"%04d-%02d-%02dT%02d",
            lt.tm_year+1900,lt.tm_mon+1,lt.tm_mday,lt.tm_hour);
        int start=-1;
        if(ht){
            for(int i=0;i<48;i++){
                char ts[24]={0};
                if(!jarr_str(ht,i,ts,sizeof(ts))) break;
                if(strncmp(ts,prefix,13)==0){ start=i; break; }
            }
        }
        if(start>=0){
            for(int k=0;k<6;k++){
                char ts[24]={0};
                if(ht&&jarr_str(ht,start+k,ts,sizeof(ts))) w.hour[k]=atoi(ts+11);
                if(htemp) w.htemp[k]=jarr_num(htemp+1,start+k,0);
                w.hprecip[k]=hpp?(int)jarr_num(hpp+1,start+k,-1):-1;
                if(hcode) w.hcode[k]=(int)jarr_num(hcode+1,start+k,0);
                w.nhours++;
            }
        }
        time_t t2=time(NULL); struct tm lt2; localtime_r(&t2,&lt2);
        snprintf(w.updated,sizeof(w.updated),"%02d:%02d",lt2.tm_hour,lt2.tm_min);
    }
    free(r);
    if(w.valid){
        xSemaphoreTake(g_lock,portMAX_DELAY);
        g_wx=w;
        xSemaphoreGive(g_lock);
        ESP_LOGI(TAG,"weather %.1fC code=%d H%.1f L%.1f",w.temp,w.code,w.tmax,w.tmin);
    }
}

// ---------- Wi-Fi ----------
static SemaphoreHandle_t g_wifi_sem;
static void wifi_evt(void*arg,esp_event_base_t base,int32_t id,void*data){
    if(base==WIFI_EVENT&&id==WIFI_EVENT_STA_START){
        esp_wifi_connect();
    } else if(base==WIFI_EVENT&&id==WIFI_EVENT_STA_DISCONNECTED){
        g_wifi_connected=0;
        if(g_wifi_sem) xSemaphoreGive(g_wifi_sem);
    } else if(base==IP_EVENT&&id==IP_EVENT_STA_GOT_IP){
        ip_event_got_ip_t *e=(ip_event_got_ip_t*)data;
        snprintf(g_ip,sizeof(g_ip),IPSTR,IP2STR(&e->ip_info.ip));
        g_wifi_connected=1;
        if(g_wifi_sem) xSemaphoreGive(g_wifi_sem);
    }
}
static int load_creds(char*ssid,size_t ss,char*pass,size_t ps){
    nvs_handle_t h;
    if(nvs_open("wifi",NVS_READONLY,&h)!=ESP_OK) return 0;
    size_t n=ss; esp_err_t e1=nvs_get_str(h,"ssid",ssid,&n);
    n=ps; esp_err_t e2=nvs_get_str(h,"pass",pass,&n);
    nvs_close(h);
    return e1==ESP_OK&&e2==ESP_OK&&ssid[0];
}
static void save_creds(const char*ssid,const char*pass){
    nvs_handle_t h;
    if(nvs_open("wifi",NVS_READWRITE,&h)!=ESP_OK) return;
    nvs_set_str(h,"ssid",ssid);
    nvs_set_str(h,"pass",pass);
    nvs_commit(h);
    nvs_close(h);
}
static void erase_creds(void){
    // Wi-Fi only; saved location (separate "loc" namespace) survives reset
    nvs_handle_t h;
    if(nvs_open("wifi",NVS_READWRITE,&h)!=ESP_OK) return;
    nvs_erase_all(h);
    nvs_commit(h);
    nvs_close(h);
}
// user location override, stored as strings in its own namespace
static void load_location(void){
    nvs_handle_t h;
    if(nvs_open("loc",NVS_READONLY,&h)!=ESP_OK) return;
    char lat[24]={0},lon[24]={0},city[32]={0};
    size_t n=sizeof(lat); esp_err_t e1=nvs_get_str(h,"lat",lat,&n);
    n=sizeof(lon); esp_err_t e2=nvs_get_str(h,"lon",lon,&n);
    n=sizeof(city); nvs_get_str(h,"city",city,&n);
    nvs_close(h);
    if(e1==ESP_OK&&e2==ESP_OK&&lat[0]&&lon[0]){
        g_lat=strtod(lat,NULL);
        g_lon=strtod(lon,NULL);
        g_loc_override=1;
        if(city[0]){
            strncpy(g_city,city,sizeof(g_city)-1);
            for(char*q=g_city;*q;q++) if(*q>='a'&&*q<='z') *q-=32;
        } else {
            snprintf(g_city,sizeof(g_city),"CUSTOM %.2f %.2f",g_lat,g_lon);
        }
        ESP_LOGI(TAG,"saved location %.4f %.4f %s",g_lat,g_lon,g_city);
    }
}
static void save_location(const char*lat,const char*lon,const char*city){
    nvs_handle_t h;
    if(nvs_open("loc",NVS_READWRITE,&h)!=ESP_OK) return;
    if(lat[0]&&lon[0]){
        nvs_set_str(h,"lat",lat);
        nvs_set_str(h,"lon",lon);
    }
    if(city[0]) nvs_set_str(h,"city",city);
    nvs_commit(h);
    nvs_close(h);
}

// provisioning web form
static void url_decode(char*dst,size_t cap,const char*src,int len){
    size_t o=0;
    for(int i=0;i<len&&o+1<cap;i++){
        char c=src[i];
        if(c=='+') c=' ';
        else if(c=='%'&&i+2<len){
            char hex[3]={src[i+1],src[i+2],0};
            c=(char)strtol(hex,NULL,16);
            i+=2;
        }
        dst[o++]=c;
    }
    dst[o]=0;
}
static int form_field(const char*body,const char*name,char*out,size_t cap){
    size_t nl=strlen(name);
    const char*p=body;
    while(p&&*p){
        if(strncmp(p,name,nl)==0&&p[nl]=='='){
            const char*v=p+nl+1;
            const char*end=strchr(v,'&');
            url_decode(out,cap,v,end?(int)(end-v):(int)strlen(v));
            return 1;
        }
        p=strchr(p,'&');
        if(p) p++;
    }
    return 0;
}
static esp_err_t root_get(httpd_req_t*req){
    // same page in setup AP and later on LAN (http://<ESP32 IP>/):
    // blank SSID/password keeps saved Wi-Fi, location fields fix weather place
    static char html[2048];
    snprintf(html,sizeof(html),
        "<!DOCTYPE html><html><head><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>Shiro Setup</title></head><body style='font-family:sans-serif;margin:2em'>"
        "<h2>Weather Clock Setup</h2>"
        "<p>Current location: %.4f, %.4f (%s)%s</p>"
        "<form method=POST action=/save>"
        "<p>SSID%s<br><input name=ssid style='width:100%%;font-size:1.2em'></p>"
        "<p>Password<br><input name=pass type=password style='width:100%%;font-size:1.2em'></p>"
        "<hr><p>Weather location (optional, overrides IP estimate)<br>"
        "Latitude<br><input name=lat inputmode=decimal placeholder='35.18' style='width:100%%;font-size:1.2em'><br>"
        "Longitude<br><input name=lon inputmode=decimal placeholder='136.91' style='width:100%%;font-size:1.2em'><br>"
        "City name (display)<br><input name=city placeholder='NAGOYA' style='width:100%%;font-size:1.2em'></p>"
        "<p><button style='font-size:1.2em;padding:.5em 2em'>Save &amp; Restart</button></p>"
        "</form></body></html>",
        g_lat,g_lon,g_city,g_loc_override?" [saved]":"",
        g_setup_mode?"":" (blank = keep current)");
    httpd_resp_set_type(req,"text/html");
    return httpd_resp_send(req,html,HTTPD_RESP_USE_STRLEN);
}
static esp_err_t save_post(httpd_req_t*req){
    char body[1024]={0};
    int got=httpd_req_recv(req,body,sizeof(body)-1);
    if(got<=0) return ESP_FAIL;
    body[got]=0;
    char ssid[33]={0},pass[65]={0},lat[24]={0},lon[24]={0},city[32]={0};
    form_field(body,"ssid",ssid,sizeof(ssid));
    form_field(body,"pass",pass,sizeof(pass));
    form_field(body,"lat",lat,sizeof(lat));
    form_field(body,"lon",lon,sizeof(lon));
    form_field(body,"city",city,sizeof(city));
    if(g_setup_mode&&!ssid[0]){
        httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"SSID required");
        return ESP_FAIL;
    }
    if((lat[0]==0)!=(lon[0]==0)){
        httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Latitude and longitude both required");
        return ESP_FAIL;
    }
    if(ssid[0]) save_creds(ssid,pass);
    if(lat[0]||city[0]) save_location(lat,lon,city);
    httpd_resp_set_type(req,"text/html");
    httpd_resp_send(req,"<h2>Saved. Restarting...</h2>",HTTPD_RESP_USE_STRLEN);
    ESP_LOGI(TAG,"settings saved (ssid=%s lat=%s lon=%s city=%s), restarting",
        ssid[0]?ssid:"(keep)",lat,lon,city);
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
    return ESP_OK;
}
// ---- setup QR generation (self-contained encoder, qr_v3.h) ----
// espressif/qrcode via component manager is not fetched under PlatformIO,
// so a fixed V3-M byte-mode encoder is bundled instead. Host-verified:
// matrix identical to python-qrcode (mask 0), zxing decodes the payload.
static void generate_setup_qr(void){
    if(g_qr_size) return;
    g_qr_size = qr_encode_v3m("WIFI:T:nopass;S:Shiro-Setup;;", g_qr);
    ESP_LOGI(TAG, "setup QR generated: %dx%d modules", g_qr_size, g_qr_size);
}

// ---- captive portal: DNS hijack (all A queries -> 192.168.4.1) ----
static void dns_task(void *arg){
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if(s < 0){ ESP_LOGW(TAG, "dns socket failed"); vTaskDelete(NULL); return; }
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(53);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if(bind(s, (struct sockaddr*)&addr, sizeof(addr)) < 0){
        ESP_LOGW(TAG, "dns bind failed"); close(s); vTaskDelete(NULL); return;
    }
    ESP_LOGI(TAG, "captive DNS server on :53");
    static uint8_t buf[512];
    while(1){
        struct sockaddr_in from; socklen_t fl = sizeof(from);
        int n = recvfrom(s, buf, sizeof(buf), 0, (struct sockaddr*)&from, &fl);
        if(n < 12) continue;
        // find end of QNAME
        int p = 12;
        while(p < n && buf[p]) p += buf[p] + 1;
        p++; // root label
        if(p + 4 > n) continue;
        int qtype = (buf[p] << 8) | buf[p + 1];
        int qend = p + 4; // end of question section
        buf[2] = 0x81; buf[3] = 0x80;           // response, no error
        buf[6] = 0; buf[7] = (qtype == 1) ? 1 : 0; // ANCOUNT (A only)
        buf[8] = buf[9] = buf[10] = buf[11] = 0;
        int out = qend;
        if(qtype == 1 && out + 16 <= (int)sizeof(buf)){
            buf[out++] = 0xC0; buf[out++] = 0x0C;      // name pointer
            buf[out++] = 0; buf[out++] = 1;            // type A
            buf[out++] = 0; buf[out++] = 1;            // class IN
            buf[out++] = 0; buf[out++] = 0; buf[out++] = 0; buf[out++] = 60; // TTL
            buf[out++] = 0; buf[out++] = 4;            // RDLEN
            buf[out++] = 192; buf[out++] = 168; buf[out++] = 4; buf[out++] = 1;
        }
        sendto(s, buf, out, 0, (struct sockaddr*)&from, fl);
    }
}
// unknown paths (captive-portal probes etc.) -> setup page
static esp_err_t captive_404(httpd_req_t *req, httpd_err_code_t err){
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static void start_setup_ap(void){
    g_setup_mode=1;
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    wifi_config_t cfg={0};
    strcpy((char*)cfg.ap.ssid,"Shiro-Setup");
    cfg.ap.ssid_len=strlen("Shiro-Setup");
    cfg.ap.max_connection=2;
    cfg.ap.authmode=WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP,&cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    httpd_config_t hc=HTTPD_DEFAULT_CONFIG();
    httpd_handle_t srv=NULL;
    if(httpd_start(&srv,&hc)==ESP_OK){
        httpd_uri_t root={.uri="/",.method=HTTP_GET,.handler=root_get};
        httpd_uri_t save={.uri="/save",.method=HTTP_POST,.handler=save_post};
        httpd_register_uri_handler(srv,&root);
        httpd_register_uri_handler(srv,&save);
        httpd_register_err_handler(srv,HTTPD_404_NOT_FOUND,captive_404);
    }
    generate_setup_qr();
    xTaskCreate(dns_task,"dns",4096,NULL,4,NULL);
    ESP_LOGI(TAG,"setup AP started: Shiro-Setup / 192.168.4.1 (captive portal)");
}

static int connect_sta(const char*ssid,const char*pass){
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    g_wifi_sem=xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT,ESP_EVENT_ANY_ID,wifi_evt,NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,IP_EVENT_STA_GOT_IP,wifi_evt,NULL));
    wifi_config_t cfg={0};
    strncpy((char*)cfg.sta.ssid,ssid,sizeof(cfg.sta.ssid)-1);
    strncpy((char*)cfg.sta.password,pass,sizeof(cfg.sta.password)-1);
    cfg.sta.threshold.authmode=WIFI_AUTH_WPA2_PSK;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA,&cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    // wait for GOT_IP or disconnect, up to ~25s, one retry
    for(int attempt=0;attempt<2;attempt++){
        int64_t deadline=esp_timer_get_time()+25000000LL;
        while(esp_timer_get_time()<deadline){
            if(xSemaphoreTake(g_wifi_sem,pdMS_TO_TICKS(1000))==pdTRUE){
                if(g_wifi_connected) return 1;
                break; // disconnected -> retry
            }
            if(g_wifi_connected) return 1;
        }
        if(g_wifi_connected) return 1;
        ESP_LOGW(TAG,"wifi connect attempt %d failed",attempt+1);
        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_wifi_connect();
    }
    return g_wifi_connected;
}

static void start_settings_server(void){
    // reachable on LAN at http://<ESP32 IP>/ to fix location without reset
    httpd_config_t hc=HTTPD_DEFAULT_CONFIG();
    httpd_handle_t srv=NULL;
    if(httpd_start(&srv,&hc)==ESP_OK){
        httpd_uri_t root={.uri="/",.method=HTTP_GET,.handler=root_get};
        httpd_uri_t save={.uri="/save",.method=HTTP_POST,.handler=save_post};
        httpd_register_uri_handler(srv,&root);
        httpd_register_uri_handler(srv,&save);
        ESP_LOGI(TAG,"settings page at http://%s/",g_ip);
    }
}

static void net_task(void*arg){
    load_location();
    char ssid[33]={0},pass[65]={0};
    if(!load_creds(ssid,sizeof(ssid),pass,sizeof(pass))){
        ESP_LOGI(TAG,"no saved wifi, setup mode");
        start_setup_ap();
        vTaskDelete(NULL);
        return;
    }
    strncpy(g_ssid,ssid,sizeof(g_ssid)-1);
    if(!connect_sta(ssid,pass)){
        ESP_LOGW(TAG,"wifi connect failed, falling back to setup AP");
        esp_wifi_stop();
        esp_wifi_deinit();
        start_setup_ap();
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG,"wifi connected, IP %s",g_ip);
    start_settings_server();
    setenv("TZ","JST-9",1);
    tzset();
    esp_sntp_config_t sntp_cfg=ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&sntp_cfg);
    fetch_geoloc();
    while(1){
        if(time(NULL)>1700000000) g_ntp_synced=1;
        wifi_ap_record_t ap;
        if(esp_wifi_sta_get_ap_info(&ap)==ESP_OK) g_rssi=ap.rssi;
        fetch_weather();
        // refresh every 30 min; if weather still invalid, retry in 60s
        int valid;
        xSemaphoreTake(g_lock,portMAX_DELAY); valid=g_wx.valid; xSemaphoreGive(g_lock);
        vTaskDelay(pdMS_TO_TICKS(valid?30*60*1000:60*1000));
    }
}

// ---------- screens ----------
static const char* wday_name(int d){
    static const char*n[]={"SUN","MON","TUE","WED","THU","FRI","SAT"};
    return n[d%7];
}
static const char* mon_name(int m){
    static const char*n[]={"JAN","FEB","MAR","APR","MAY","JUN","JUL","AUG","SEP","OCT","NOV","DEC"};
    return n[m%12];
}
static void get_local(struct tm*lt){
    time_t now=time(NULL);
    localtime_r(&now,lt);
}
static void footer_status(void){
    char buf[40];
    if(g_setup_mode) snprintf(buf,sizeof(buf),"SETUP MODE");
    else if(g_wifi_connected) snprintf(buf,sizeof(buf),"WIFI OK %dDBM",g_rssi);
    else snprintf(buf,sizeof(buf),"WIFI...");
    text_c(H-15,buf,1,COL_DIM);
}
// Landscape layouts. Content kept >=14px from sides, >=12px from top/bottom
// (rounded corners, ~12px radius assumed); background fills full frame.
static void draw_setup(void){
    bg();
    if(g_qr_size > 0){
        // QR left: 29 modules + 8 quiet = 37, 4px/module = 148px card
        int scale = (H - 24) / (g_qr_size + 8);
        if(scale < 1) scale = 1;
        int total = (g_qr_size + 8) * scale;
        int x0 = 14, y0 = (H - total) / 2;
        rect(x0, y0, x0 + total - 1, y0 + total - 1, C(255,255,255));
        for(int y = 0; y < g_qr_size; y++)
            for(int x = 0; x < g_qr_size; x++)
                if(g_qr[y * QR_MAX + x]){
                    int px0 = x0 + (x + 4) * scale, py0 = y0 + (y + 4) * scale;
                    rect(px0, py0, px0 + scale - 1, py0 + scale - 1, C(0,0,0));
                }
        int tx = x0 + total + 16; // 178
        text(tx, 22, "WI-FI SETUP", 2, COL_ACCENT);
        text(tx, 52, "1. SCAN QR", 1, COL_WHITE);
        text(tx, 68, "   JOIN AP:", 1, COL_WHITE);
        text(tx, 84, "SHIRO-SETUP", 2, COL_WARM);
        text(tx, 112, "2. FORM OPENS", 1, COL_WHITE);
        text(tx, 128, "   OR OPEN", 1, COL_WHITE);
        text(tx, 144, "192.168.4.1", 1, COL_DIM);
    } else {
        text_c(24,"WI-FI SETUP",2,COL_ACCENT);
        text_c(58,"1. JOIN AP: SHIRO-SETUP",2,COL_WARM);
        text_c(88,"2. OPEN 192.168.4.1",2,COL_WHITE);
        text_c(118,"3. ENTER HOME WI-FI SSID + PASSWORD",1,COL_WHITE);
    }
    flush();
}
static void draw_main(void){
    bg();
    struct tm lt; get_local(&lt);
    char buf[96];
    // left: clock
    if(g_ntp_synced){
        snprintf(buf,sizeof(buf),"%s %d %s",mon_name(lt.tm_mon),lt.tm_mday,wday_name(lt.tm_wday));
        text_cx(92,16,buf,2,COL_DIM);
        big_time(16,42,lt.tm_hour,lt.tm_min,COL_WHITE);
        snprintf(buf,sizeof(buf),":%02d JST",lt.tm_sec);
        text_cx(92,106,buf,2,COL_ACCENT);
    } else {
        text_cx(92,16,"-- ---",2,COL_DIM);
        big_time(16,42,0,0,COL_DIM);
        text_cx(92,106,g_wifi_connected?"NTP SYNC...":"WI-FI CONNECT...",1,COL_ACCENT);
    }
    text_cx(92,136,"BOOT: DETAIL",1,COL_LINE);
    rect(184,18,185,H-18,COL_LINE);
    // right: weather (zone center x=248, content 196..304)
    weather_t w;
    xSemaphoreTake(g_lock,portMAX_DELAY); w=g_wx; xSemaphoreGive(g_lock);
    if(w.valid){
        draw_wx_icon(218,48,w.code,1);
        snprintf(buf,sizeof(buf),"%.1f",w.temp);
        text(248,30,buf,3,COL_WHITE);
        ring(248+text_w(buf,3)+7,36,3,1,COL_WHITE);
        text_cx(248,74,wx_text(w.code),1,COL_ACCENT);
        snprintf(buf,sizeof(buf),"H %.0f  L %.0f",w.tmax,w.tmin);
        text_cx(248,90,buf,2,COL_WHITE);
        snprintf(buf,sizeof(buf),"HUM %.0f%% WIND %.0f",w.humidity,w.wind);
        text_cx(248,116,buf,1,COL_DIM);
        snprintf(buf,sizeof(buf),"%s UPD %s",g_city,w.updated);
        if(text_w(buf,1)>108) snprintf(buf,sizeof(buf),"UPD %s",w.updated);
        text_cx(248,132,buf,1,COL_DIM);
    } else {
        draw_wx_icon(248,56,2,1);
        text_cx(248,96,g_wifi_connected?"LOADING WEATHER...":"WAITING WI-FI...",1,COL_DIM);
    }
    footer_status();
    flush();
}
static void draw_wx_detail(void){
    bg();
    char buf[96];
    text(16,14,"WEATHER DETAIL",2,COL_ACCENT);
    weather_t w;
    xSemaphoreTake(g_lock,portMAX_DELAY); w=g_wx; xSemaphoreGive(g_lock);
    if(!w.valid){
        text_c(80,"NO DATA YET",2,COL_DIM);
        footer_status(); flush(); return;
    }
    snprintf(buf,sizeof(buf),"%.1fC %s  H %.1f L %.1f  RAIN MAX %d%%",
        w.temp,wx_text(w.code),w.tmax,w.tmin,w.precip_max);
    if(text_w(buf,1)>W-32) snprintf(buf,sizeof(buf),"%.1fC %s H %.1f L %.1f",
        w.temp,wx_text(w.code),w.tmax,w.tmin);
    text(16,38,buf,1,COL_WHITE);
    rect(16,54,W-16,55,COL_LINE);
    // 6 hourly columns
    for(int i=0;i<w.nhours;i++){
        int cx=42+i*47;
        snprintf(buf,sizeof(buf),"%02d:00",w.hour[i]);
        text_cx(cx,64,buf,1,i==0?COL_WARM:COL_DIM);
        draw_wx_icon(cx,94,w.hcode[i],0);
        snprintf(buf,sizeof(buf),"%.1f",w.htemp[i]);
        text_cx(cx,112,buf,2,COL_WHITE);
        if(w.hprecip[i]>=0) snprintf(buf,sizeof(buf),"%d%%",w.hprecip[i]);
        else snprintf(buf,sizeof(buf),"-");
        text_cx(cx,132,buf,1,COL_RAIN);
    }
    snprintf(buf,sizeof(buf),"HUM %.0f%% WIND %.0fKM/H  %s UPD %s",
        w.humidity,w.wind,g_city,w.updated);
    if(text_w(buf,1)>W-32) snprintf(buf,sizeof(buf),"HUM %.0f%% WIND %.0fKM/H UPD %s",
        w.humidity,w.wind,w.updated);
    text(16,148,buf,1,COL_DIM);
    flush();
}
static void draw_clock_detail(void){
    bg();
    char buf[96];
    struct tm lt; get_local(&lt);
    text(16,14,"CLOCK / INFO",2,COL_ACCENT);
    if(g_ntp_synced){
        snprintf(buf,sizeof(buf),"%04d-%02d-%02d %s",lt.tm_year+1900,lt.tm_mon+1,lt.tm_mday,wday_name(lt.tm_wday));
        text(16,40,buf,2,COL_WHITE);
        big_time(16,66,lt.tm_hour,lt.tm_min,COL_WHITE);
        snprintf(buf,sizeof(buf),":%02d",lt.tm_sec);
        text(178,86,buf,3,COL_ACCENT);
    } else {
        text(16,60,"TIME NOT SYNCED",2,COL_DIM);
    }
    int y=132;
    snprintf(buf,sizeof(buf),"NTP %s   WI-FI %s %dDBM",
        g_ntp_synced?"SYNCED":"WAITING",g_wifi_connected?"OK":"---",g_rssi);
    text(16,y,buf,1,COL_WHITE);
    snprintf(buf,sizeof(buf),"SSID %s  IP %s",g_ssid[0]?g_ssid:"-",g_ip);
    if(text_w(buf,1)>W-32) snprintf(buf,sizeof(buf),"IP %s",g_ip);
    text(16,y+16,buf,1,COL_DIM);
    int64_t up=esp_timer_get_time()/1000000;
    snprintf(buf,sizeof(buf),"LOC %.2f %.2f%s  UPTIME %lldH %02lldM",
        g_lat,g_lon,g_loc_override?"*":"",(long long)up/3600,(long long)(up%3600)/60);
    text(16,y+32,buf,1,COL_DIM);
    flush();
}
static void draw_reset_msg(void){
    bg();
    text_c(66,"WI-FI RESET",2,COL_WARM);
    text_c(94,"RESTARTING...",1,COL_WHITE);
    flush();
}

// ---------- app ----------
void app_main(void){
    esp_err_t e=nvs_flash_init();
    if(e==ESP_ERR_NVS_NO_FREE_PAGES||e==ESP_ERR_NVS_NEW_VERSION_FOUND){
        nvs_flash_erase();
        nvs_flash_init();
    }
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    setenv("TZ","JST-9",1);
    tzset();
    g_lock=xSemaphoreCreateMutex();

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
    esp_lcd_panel_set_gap(panel,34,0);
    esp_lcd_panel_disp_on_off(panel,true);

    ledc_timer_config_t t={.speed_mode=LEDC_LOW_SPEED_MODE,.timer_num=LEDC_TIMER_0,
        .duty_resolution=LEDC_TIMER_10_BIT,.freq_hz=5000,.clk_cfg=LEDC_AUTO_CLK};
    ledc_timer_config(&t);
    ledc_channel_config_t ch={.gpio_num=22,.speed_mode=LEDC_LOW_SPEED_MODE,
        .channel=LEDC_CHANNEL_0,.timer_sel=LEDC_TIMER_0,.duty=410,.hpoint=0};
    ledc_channel_config(&ch);

    gpio_config_t btn={.pin_bit_mask=1ULL<<9,.mode=GPIO_MODE_INPUT,
        .pull_up_en=GPIO_PULLUP_ENABLE};
    gpio_config(&btn);

    xTaskCreate(net_task,"net",8192,NULL,5,NULL);

    enum { SCR_MAIN, SCR_WX, SCR_CLOCK };
    int screen=SCR_MAIN;
    int prev_btn=1;
    int64_t press_start=0, last_action=esp_timer_get_time();
    int last_sec=-1, force=1;
    ESP_LOGI(TAG,"ready. BOOT: screen, long press: wifi reset");
    while(1){
        int64_t now=esp_timer_get_time();
        int btn_now=gpio_get_level(9);
        if(prev_btn==1&&btn_now==0){
            press_start=now;
        } else if(prev_btn==0&&btn_now==1){
            int64_t held=now-press_start;
            if(held>=2000000){
                draw_reset_msg();
                erase_creds();
                vTaskDelay(pdMS_TO_TICKS(600));
                esp_restart();
            } else if(held>=30000){
                screen=(screen+1)%3;
                last_action=now;
                force=1;
            }
        }
        prev_btn=btn_now;
        if(screen!=SCR_MAIN&&now-last_action>10000000LL){
            screen=SCR_MAIN;
            force=1;
        }
        struct tm lt; get_local(&lt);
        if(force||lt.tm_sec!=last_sec){
            last_sec=lt.tm_sec;
            force=0;
            if(g_setup_mode) draw_setup();
            else if(screen==SCR_MAIN) draw_main();
            else if(screen==SCR_WX) draw_wx_detail();
            else draw_clock_detail();
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
