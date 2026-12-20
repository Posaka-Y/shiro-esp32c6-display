// Minimal QR encoder: fixed Version 3, ECC level M, byte mode, mask 0.
// 29x29 modules, 44 data codewords (max 42 payload bytes), 26 ECC codewords,
// single block. Written for the fixed setup payload
// "WIFI:T:nopass;S:Shiro-Setup;;" (29 bytes). No external dependencies.
// modules[] must hold 29*29 bytes; filled with 0/1, row-major (y*29+x).
// Returns 29 on success, 0 if payload too long.
#pragma once
#include <stdint.h>
#include <string.h>

#define QR_V3_SIZE 29
#define QR_V3_DATA_CW 44
#define QR_V3_ECC_CW 26

static uint8_t qr_gf_exp[512];
static uint8_t qr_gf_log[256];
static void qr_gf_init(void){
    int x = 1;
    for(int i = 0; i < 255; i++){
        qr_gf_exp[i] = (uint8_t)x;
        qr_gf_log[x] = (uint8_t)i;
        x <<= 1;
        if(x & 0x100) x ^= 0x11D;
    }
    for(int i = 255; i < 512; i++) qr_gf_exp[i] = qr_gf_exp[i - 255];
}
static uint8_t qr_gf_mul(uint8_t a, uint8_t b){
    return (a && b) ? qr_gf_exp[qr_gf_log[a] + qr_gf_log[b]] : 0;
}

static int qr_encode_v3m(const char *text, uint8_t *modules){
    int len = (int)strlen(text);
    if(len > 42) return 0;
    qr_gf_init();

    // --- data codewords ---
    uint8_t data[QR_V3_DATA_CW];
    memset(data, 0, sizeof(data));
    int bitpos = 0;
    // append bits helper via macro-like inline code
    #define QR_PUT(val, nbits) do { \
        for(int i = (nbits) - 1; i >= 0; i--){ \
            if(((val) >> i) & 1) data[bitpos >> 3] |= 0x80 >> (bitpos & 7); \
            bitpos++; \
        } } while(0)
    QR_PUT(0x4, 4);          // byte mode
    QR_PUT(len, 8);          // length
    for(int i = 0; i < len; i++){ int ch = (uint8_t)text[i]; QR_PUT(ch, 8); }
    int term = QR_V3_DATA_CW * 8 - bitpos;
    if(term > 4) term = 4;
    QR_PUT(0, term);
    while(bitpos & 7) QR_PUT(0, 1);
    for(int pad = 0xEC; bitpos < QR_V3_DATA_CW * 8; pad ^= 0xEC ^ 0x11)
        QR_PUT(pad, 8);
    #undef QR_PUT

    // --- Reed-Solomon ECC ---
    uint8_t gen[QR_V3_ECC_CW];
    memset(gen, 0, sizeof(gen));
    gen[QR_V3_ECC_CW - 1] = 1;
    int root = 1;
    for(int i = 0; i < QR_V3_ECC_CW; i++){
        for(int j = 0; j < QR_V3_ECC_CW; j++){
            gen[j] = qr_gf_mul(gen[j], (uint8_t)root);
            if(j + 1 < QR_V3_ECC_CW) gen[j] ^= gen[j + 1];
        }
        root = qr_gf_mul((uint8_t)root, 0x02);
    }
    uint8_t ecc[QR_V3_ECC_CW];
    memset(ecc, 0, sizeof(ecc));
    for(int i = 0; i < QR_V3_DATA_CW; i++){
        uint8_t factor = data[i] ^ ecc[0];
        memmove(ecc, ecc + 1, QR_V3_ECC_CW - 1);
        ecc[QR_V3_ECC_CW - 1] = 0;
        for(int j = 0; j < QR_V3_ECC_CW; j++)
            ecc[j] ^= qr_gf_mul(gen[j], factor);
    }

    // --- module placement ---
    const int S = QR_V3_SIZE;
    static uint8_t func[QR_V3_SIZE * QR_V3_SIZE];
    memset(modules, 0, S * S);
    memset(func, 0, sizeof(func));
    #define QR_SET(x, y, v) do { \
        if((x) >= 0 && (x) < S && (y) >= 0 && (y) < S){ \
            modules[(y) * S + (x)] = (v); func[(y) * S + (x)] = 1; \
        } } while(0)

    // timing
    for(int i = 0; i < S; i++){
        QR_SET(i, 6, (i % 2 == 0));
        QR_SET(6, i, (i % 2 == 0));
    }
    // finder patterns + separators
    const int finder[3][2] = {{3,3},{S-4,3},{3,S-4}};
    for(int f = 0; f < 3; f++){
        for(int dy = -4; dy <= 4; dy++)
            for(int dx = -4; dx <= 4; dx++){
                int d = dx > dy ? dx : dy;
                int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
                d = adx > ady ? adx : ady;
                QR_SET(finder[f][0] + dx, finder[f][1] + dy, d != 2 && d != 4);
            }
    }
    // alignment pattern (only (22,22) for V3)
    for(int dy = -2; dy <= 2; dy++)
        for(int dx = -2; dx <= 2; dx++){
            int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
            int d = adx > ady ? adx : ady;
            QR_SET(22 + dx, 22 + dy, d != 1);
        }
    // reserve format info areas (filled below)
    for(int i = 0; i <= 5; i++) QR_SET(8, i, 0);
    QR_SET(8, 7, 0); QR_SET(8, 8, 0); QR_SET(7, 8, 0);
    for(int i = 9; i < 15; i++) QR_SET(14 - i, 8, 0);
    for(int i = 0; i < 8; i++) QR_SET(S - 1 - i, 8, 0);
    for(int i = 8; i < 15; i++) QR_SET(8, S - 15 + i, 0);
    QR_SET(8, S - 8, 1); // dark module

    // data bits (data+ecc, then 7 remainder bits), zigzag, mask 0
    int total_bits = (QR_V3_DATA_CW + QR_V3_ECC_CW) * 8 + 7;
    int bi = 0;
    for(int right = S - 1; right >= 1; right -= 2){
        if(right == 6) right = 5;
        for(int vert = 0; vert < S; vert++){
            for(int j = 0; j < 2; j++){
                int x = right - j;
                int upward = ((right + 1) & 2) == 0;
                int y = upward ? S - 1 - vert : vert;
                if(func[y * S + x]) continue;
                int bit = 0;
                if(bi < QR_V3_DATA_CW * 8)
                    bit = (data[bi >> 3] >> (7 - (bi & 7))) & 1;
                else if(bi < (QR_V3_DATA_CW + QR_V3_ECC_CW) * 8){
                    int k = bi - QR_V3_DATA_CW * 8;
                    bit = (ecc[k >> 3] >> (7 - (k & 7))) & 1;
                }
                if(((x + y) & 1) == 0) bit ^= 1; // mask 0
                modules[y * S + x] = (uint8_t)bit;
                bi++;
                if(bi >= total_bits) break;
            }
            if(bi >= total_bits) break;
        }
        if(bi >= total_bits) break;
    }

    // format information: ECC M (00) + mask 0 (000) -> 5 data bits
    int fmt = 0;
    int rem = fmt;
    for(int i = 0; i < 10; i++)
        rem = (rem << 1) ^ (((rem >> 9) & 1) ? 0x537 : 0);
    int bits = ((fmt << 10) | rem) ^ 0x5412;
    for(int i = 0; i <= 5; i++) modules[i * S + 8] = (bits >> i) & 1;
    modules[7 * S + 8] = (bits >> 6) & 1;
    modules[8 * S + 8] = (bits >> 7) & 1;
    modules[8 * S + 7] = (bits >> 8) & 1;
    for(int i = 9; i < 15; i++) modules[8 * S + (14 - i)] = (bits >> i) & 1;
    for(int i = 0; i < 8; i++) modules[8 * S + (S - 1 - i)] = (bits >> i) & 1;
    for(int i = 8; i < 15; i++) modules[(S - 15 + i) * S + 8] = (bits >> i) & 1;
    modules[(S - 8) * S + 8] = 1; // dark module
    #undef QR_SET
    return S;
}
